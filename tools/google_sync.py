"""Transfer MetroList favorites and YouTube playlist metadata through the SD."""

import argparse
import csv
import io
import json
import os
from pathlib import Path
import tempfile

DRIVE_SCOPE = "https://www.googleapis.com/auth/drive.appdata"
YOUTUBE_SCOPE = "https://www.googleapis.com/auth/youtube.readonly"
SNAPSHOT = "metrolist-favorites-v1.json"
LIMIT = 256


def atomic_write(path, data):
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as file:
        temporary = Path(file.name)
        try:
            file.write(data)
            file.flush()
            os.fsync(file.fileno())
        except BaseException:
            file.close()
            temporary.unlink(missing_ok=True)
            raise
    try:
        temporary.replace(path)
    finally:
        temporary.unlink(missing_ok=True)


def favorites(lines):
    if not isinstance(lines, list) or len(lines) > LIMIT:
        raise ValueError("Formato o tamaño de favoritos inválido.")
    for name in lines:
        if (not isinstance(name, str) or not name.lower().endswith((".wav", ".mp3", ".ogg"))
                or not 4 < len(name.encode("utf-8")) < 256
                or any(c in "/\\:" or ord(c) < 32 for c in name)):
            raise ValueError("Nombre de pista inválido.")
    return list(dict.fromkeys(lines))


def pages(method, **arguments):
    while True:
        response = method(**arguments).execute()
        yield from response.get("items", [])
        token = response.get("nextPageToken")
        if not token:
            return
        arguments["pageToken"] = token


def youtube(service, output):
    def label(value):
        return " ".join(value.split())[:75]

    rows = []
    for playlist in pages(service.playlists().list, part="snippet", mine=True, maxResults=50):
        title = label(playlist["snippet"]["title"])
        rows.append(f"[{title}]")
        if len(rows) == LIMIT:
            break
        for item in pages(service.playlistItems().list, part="snippet",
                          playlistId=playlist["id"], maxResults=50):
            rows.append("  " + label(item["snippet"]["title"]))
            if len(rows) == LIMIT:
                break
        if len(rows) == LIMIT:
            break
    atomic_write(output, ("\n".join(rows) + "\n").encode("utf-8"))
    print(f"{len(rows)} filas de metadatos importadas.")


def import_music(source, output):
    with source.open(encoding="utf-8-sig", newline="") as file:
        reader = csv.DictReader(file)
        columns = {name.strip().casefold(): name for name in reader.fieldnames or []}
        fields = ("song title", "artist name", "album title")
        if any(field not in columns for field in fields):
            raise ValueError("Usa el CSV de canciones de YouTube Music con cabeceras en inglés.")
        rows = set()
        for item in reader:
            parts = [" ".join((item.get(columns[field]) or "").split()) for field in fields]
            if parts[0]:
                rows.add("\t".join(part.encode("utf-8")[:80].decode("utf-8", "ignore") for part in parts))
    data = "\n".join(sorted(rows, key=str.casefold)) + "\n"
    atomic_write(output, data.encode("utf-8"))
    print(f"{len(rows)} canciones importadas.")


def drive(service, operation, path):
    from googleapiclient.http import MediaIoBaseUpload

    files = service.files()
    snapshots = pages(files.list, spaces="appDataFolder",
                      q=f"name = '{SNAPSHOT}' and trashed = false",
                      fields="nextPageToken,files(id)", orderBy="createdTime desc")
    current = next(snapshots, None)
    if operation == "drive-backup":
        tracks = favorites(path.read_text(encoding="utf-8").splitlines())
        payload = json.dumps({"version": 1, "favorites": tracks},
                             ensure_ascii=False).encode("utf-8")
        media = MediaIoBaseUpload(io.BytesIO(payload), mimetype="application/json")
        files.create(body={"name": SNAPSHOT, "parents": ["appDataFolder"]},
                     media_body=media, fields="id").execute()
    else:
        if current is None:
            raise ValueError("No hay una copia de favoritos en Drive.")
        payload = json.loads(files.get_media(fileId=current["id"]).execute())
        if not isinstance(payload, dict) or payload.get("version") != 1:
            raise ValueError("Versión de copia incompatible.")
        tracks = favorites(payload.get("favorites"))
        if path.exists():
            with tempfile.NamedTemporaryFile(dir=path.parent, prefix="favorites.",
                                             suffix=".bak", delete=False) as backup:
                backup.write(path.read_bytes())
            print(f"Copia local anterior: {backup.name}")
        atomic_write(path, "".join(f"{name}\n" for name in tracks).encode("utf-8"))
    print(f"{len(tracks)} favoritos procesados.")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("operation", choices=("drive-backup", "drive-restore", "youtube", "ytmusic-import"))
    parser.add_argument("--sd", required=True, type=Path, help="raíz de la tarjeta SD")
    parser.add_argument("--client", type=Path, help="JSON OAuth de aplicación de escritorio")
    parser.add_argument("--csv", type=Path, help="CSV de canciones de biblioteca de YouTube Music")
    args = parser.parse_args()
    root = args.sd / "3ds" / "MetroList-3DS"
    if not root.is_dir():
        parser.error("No se encontró la carpeta de MetroList en la SD.")
    if args.operation == "ytmusic-import":
        if not args.csv:
            parser.error("Indica el CSV de YouTube Music con --csv.")
        import_music(args.csv, root / "ytmusic.txt")
        return
    if not args.client:
        parser.error("Indica el JSON OAuth con --client.")

    from google_auth_oauthlib.flow import InstalledAppFlow
    from googleapiclient.discovery import build

    is_youtube = args.operation == "youtube"
    flow = InstalledAppFlow.from_client_secrets_file(
        str(args.client), [YOUTUBE_SCOPE if is_youtube else DRIVE_SCOPE])
    credentials = flow.run_local_server(host="127.0.0.1", port=0, access_type="online")
    if is_youtube:
        youtube(build("youtube", "v3", credentials=credentials), root / "youtube.txt")
    else:
        drive(build("drive", "v3", credentials=credentials), args.operation, root / "favorites.txt")


if __name__ == "__main__":
    main()
