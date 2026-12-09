# MetroList 3DS

Prototipo homebrew en C para New Nintendo 3DS con Luma3DS. El repositorio incluye código fuente y un flujo de compilación para Homebrew Launcher (.3dsx) y menú HOME (.cia). La compilación ARM, la instalación y la reproducción en consola están pendientes de verificación.

## Descargar

Los enlaces se activan al publicar la versión de prueba `v0.1.0`. La publicación se ejecuta manualmente desde Actions en `main` y requiere que termine la compilación de ambos formatos. El QR apunta directamente al archivo CIA para usarlo con la instalación remota de FBI. Si la instalación remota no puede seguir la descarga de GitHub, descarga el CIA en otro dispositivo y cópialo a la SD.

[Descargar CIA](https://github.com/CapiloboYT/Metrolist3DS/releases/download/v0.1.0/MetroList-3DS.cia) · [Descargar 3DSX](https://github.com/CapiloboYT/Metrolist3DS/releases/download/v0.1.0/MetroList-3DS.3dsx) · [Ver QR del CIA](https://github.com/CapiloboYT/Metrolist3DS/releases/download/v0.1.0/MetroList-3DS-QR.png)

## Reproducir y guardar

Reproduce WAV PCM de 16 bits, MP3 y Ogg Vorbis locales. Copia los archivos a `/3ds/MetroList-3DS/music/` en la SD. Para mostrar una portada, guarda un JPEG cuadrado en la misma carpeta con el nombre base de la pista, por ejemplo `pista.mp3` y `pista.jpg`. Admite imágenes de hasta 1024 × 1024 y 1 MiB. En la pantalla inferior puedes tocar las pestañas, las filas, el buscador y los controles.

| Botón | Acción |
|---|---|
| Izquierda / derecha | Cambiar entre Biblioteca, Favoritos, Canciones, Listas y Explorar. |
| Arriba / abajo | Seleccionar una fila. |
| A | Abrir la pista seleccionada. Durante la reproducción, pausar o continuar. |
| X | Añadir o quitar un favorito local. En Explorar, consultar música popular. |
| Y | Buscar dentro de la vista. En Explorar, buscar música en YouTube en tiempo real. |
| L / R | Seleccionar y reproducir la pista anterior o siguiente. |
| SELECT | Activar o desactivar la reproducción consecutiva de la lista actual. |
| START | Abrir el menú Red y salir de la aplicación. |
| ZL / ZR | Guardar o reproducir el WAV de la URL configurada en Red. |
| B | Cancelar la tarea o limpiar el filtro. |

Para HTTPS, coloca un archivo PEM de autoridades raíz de confianza en `/config/ssl/cacert.pem` y comprueba la fecha de la consola. Usa la URL final del archivo porque el cliente espera HTTP 200 y mantiene desactivadas las redirecciones. La descarga tiene un límite de 128 MiB y muestra el progreso cuando el servidor indica el tamaño. Tras confirmar el permiso para descargar, elige un nombre WAV. El archivo temporal se renombra después de completar la transferencia y verificar las muestras declaradas.

## Compilar

Instala devkitPro con el grupo `3ds-dev` y el paquete `3ds-curl`. Con sus variables de entorno activas, ejecuta `make` para el 3DSX. Con `cxitool` y `makerom` disponibles, ejecuta `make cia` para ambas salidas. El CIA usa un identificador de título provisional que se puede cambiar con `TITLE_ID`; verifica que sea único antes de distribuirlo. Ambas salidas usan el icono predeterminado de libctru.

El [flujo de GitHub Actions](.github/workflows/build.yml) instala las dependencias, ejecuta la prueba portable y solicita las dos salidas como artefactos de la ejecución. La imagen de devkitPro y la rama de cxitool se resuelven durante la ejecución. El flujo requiere una primera ejecución real para confirmar dependencias, enlace ARM y generación del CIA.

```sh
cc -std=c11 -Wall -Wextra -Werror source/wav.c tests/wav_test.c -o wav-test
./wav-test
```

En una New 3DS, comprueba los dos formatos por separado. Abre un WAV mono y otro estéreo. Prueba pausa, cancelación, pérdida de Wi-Fi, rechazo de certificados, descarga truncada y reproducción de la copia en modo avión. Si NDSP falla al arrancar, comprueba que la instalación homebrew disponga del firmware DSP requerido por libctru.

## Decisiones de arquitectura

Spotify3DS organiza la aplicación alrededor de un cliente nativo de dos pantallas y una API remota. Su asistente de configuración se ejecuta en el ordenador y su reproducción depende de Spotify Connect. También documenta pruebas de host, una prueba en Azahar y empaquetado para ambos formatos. MetroList adopta el reparto de estado y controles entre pantallas, el trabajo de red fuera del hilo de interfaz y las pruebas portables. La fuente de audio es un archivo de la SD o un WAV servido directamente por HTTPS. [Spotify3DS](https://github.com/avncharlie/spotify3ds) · [Notas de desarrollo](https://github.com/avncharlie/spotify3ds/blob/main/DEVELOPMENT.md)

El hilo principal gestiona botones, teclado y pantallas. El trabajador lee el WAV, alimenta tres búferes lineales de NDSP y realiza las descargas. El lector RIFF es independiente de libctru y curl. El límite de 64 KiB para la cabecera mantiene acotado el almacenamiento de metadatos. El streaming actual se limita a archivos finitos que pueden entregarse en orden, sin saltos ni búsqueda.

## Sincronización con Google

El programa auxiliar `tools/google_sync.py` usa el navegador del ordenador para iniciar sesión. Necesitas un proyecto de Google Cloud con Drive API y YouTube Data API v3 activadas, un cliente OAuth de tipo aplicación de escritorio y el JSON de ese cliente fuera del repositorio. Si el proyecto está en pruebas, añade tu cuenta a sus usuarios de prueba. [OAuth de escritorio](https://developers.google.com/identity/protocols/oauth2/native-app)

```powershell
python -m pip install -r tools/requirements.txt
python tools/google_sync.py drive-backup --sd E:\ --client client_secret.json
python tools/google_sync.py drive-restore --sd E:\ --client client_secret.json
python tools/google_sync.py youtube --sd E:\ --client client_secret.json
```

Cambia `E:\` por la raíz de tu SD. Para Drive, primero marca alguna pista con X en la consola. La copia guarda los nombres de los archivos favoritos y la restauración conserva una copia del archivo local anterior. Las pistas deben existir en la SD de destino. Para YouTube, vuelve a insertar la SD y abre la pestaña Mis listas. Verás hasta 256 filas de títulos de tus listas y vídeos. [Datos de aplicación en Drive](https://developers.google.com/workspace/drive/api/guides/appdata) · [Listas de YouTube](https://developers.google.com/youtube/v3/docs/playlistItems/list)

Para **Mis canciones**, exporta tu biblioteca de YouTube Music en CSV, con cabeceras en inglés. Después de importarla puedes buscar por título, artista o álbum desde la consola, sin introducir enlaces. La vista muestra hasta 256 coincidencias por búsqueda. Los resultados son metadatos. [Campos del CSV](https://developers.google.com/data-portability/schema-reference/youtube)

```powershell
python tools/google_sync.py ytmusic-import --sd E:\ --csv 'music library songs.csv'
```

## Explorar en vivo

Activa YouTube Data API v3 en Google Cloud y crea una clave restringida a esa API. Guarda solo la clave en /3ds/MetroList-3DS/youtube-api-key.txt en la SD y coloca el PEM de confianza indicado arriba. La consola solicita los resultados por HTTPS al pulsar X o Y en **Explorar**. La lista popular usa la región predeterminada de la API. El catálogo consulta videos musicales públicos de YouTube. Tu biblioteca personal de YouTube Music se consulta en **Canciones**, mediante su CSV importado. Las funciones de búsqueda devuelven títulos y canales. La reproducción usa archivos de la SD o WAV autorizados por HTTPS. [Búsqueda de YouTube](https://developers.google.com/youtube/data/reference/rest/v3/search/list) · [Videos populares](https://developers.google.com/youtube/data/reference/rest/v3/videos/list)
