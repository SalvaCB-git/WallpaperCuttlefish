<p align="center"><img src="docs/logo.png" width="160" alt="WallpaperCuttlefish"></p>

# WallpaperCuttlefish

*[Read in English](README.md)*

Vídeos y GIF como fondo de escritorio de Windows 11, para quien no quiere notar que están ahí.

<p align="center"><img src="docs/demo.gif" width="800" alt="Un vídeo y luego otro, elegidos en la ventana de ajustes y en marcha en el escritorio que hay detrás"></p>

Es un programa nativo pequeño (C++ y Win32, sin dependencias) construido alrededor de una regla: **lo que no se ve no
trabaja**. En cuanto tus ventanas tapan el fondo de un monitor, su vídeo se para. Si no hay ningún vídeo a la vista, el
programa que los reproduce se cierra: la tarjeta gráfica no tiene nada que hacer y la memoria queda libre.

| Vídeos a la vista | Memoria privada | CPU, de todo el procesador | Tarjeta gráfica |
|---|---|---|---|
| Ninguno: tapados, sesión bloqueada o pantalla apagada | 1 MB | 0 % | en reposo |
| Uno, 2560x1440 a 60 fps | 39 MB | 0,18 % | +1 W |
| Dos, 2560x1440 y 1920x1080 a 60 fps | 56 MB | 0,35 % | +4 a 7 W |
| Dos, a 30 fps | 55 MB | 0,2 % | +1 W |

<sub>Windows 11 25H2, Intel Core i5-12600KF y GeForce RTX 4070 Ti. Mostrar la imagen le cuesta además al propio Windows (el
proceso `dwm.exe`) entre un 0,2 y un 0,3 % del procesador. La memoria es el conjunto de trabajo privado; la comprometida llega a 180 MB.</sub>

## Requisitos

- Windows 11 24H2 o posterior, de 64 bits (x64).
- **Solo se ha probado en 25H2 (compilación 26200)** y con una tarjeta NVIDIA. Debería funcionar en las demás, pero nadie lo
  ha comprobado.

## Descarga

Está en [Releases](https://github.com/SalvaCB-git/WallpaperCuttlefish/releases):

- **`WallpaperCuttlefish-x.y.z-setup.exe`**: instalador. No pide permisos de administrador, arranca con Windows y se quita
  desde *Configuración > Aplicaciones > Aplicaciones instaladas*.
- **`WallpaperCuttlefish-x.y.z-portable.zip`**: descomprímelo donde quieras y abre `WallpaperCuttlefish.exe`. Solo arranca
  con Windows si marcas la casilla en sus ajustes.

Los archivos no llevan firma digital, así que SmartScreen mostrará *«Windows protegió su PC»* la primera vez. Si confías en
este proyecto, pulsa *Más información > Ejecutar de todas formas*. Si no, puedes [compilarlo tú](#compilar).

Antes, cierra Wallpaper Engine, Lively o cualquier programa parecido: todos quieren el mismo sitio, detrás de los iconos.

## Uso

Abre WallpaperCuttlefish o haz clic en su icono del área de notificación. Elige un monitor, pulsa **Añadir** y escoge un
vídeo o un GIF. Cada monitor lleva su propio fondo, o conserva el de Windows.

Puedes escoger varios archivos a la vez. Se añaden uno detrás de otro: el primero se pone en el escritorio y los demás
esperan en la biblioteca.

Al añadir un vídeo se crea una copia ligera, sin sonido, del tamaño de tu monitor y en el formato que menos esfuerzo le
cuesta a la tarjeta gráfica. Por eso consume tan poco, también con un vídeo en 4K. Un minuto de 1440p a 60 fps suele
ocupar hasta 170 MB; los vídeos muy cargados, como un cielo lleno de estrellas en movimiento, pueden ocupar el doble o más. Tu archivo original no se toca, y después puedes moverlo o borrarlo.

| Ajuste | Qué hace |
|---|---|
| Encaje | Rellena el monitor recortando los bordes, o muestra el vídeo entero con bandas negras |
| Pausar | Deja la imagen quieta hasta que lo quites |
| Congelar si se ve menos de | Con solo una franja del fondo a la vista, el vídeo se para. Un 10 % si no lo cambias |
| Congelar mientras esté abierto | Para los programas que necesitan todo el equipo: mientras uno de ellos esté abierto, todo se para. La lista trae lo que tienes abierto, lo instalado y los juegos que Windows ha visto |
| Arrancar con Windows | Se abre al iniciar sesión |
| Mostrar el icono | El del área de notificación. Si lo ocultas, abre otra vez WallpaperCuttlefish para ver los ajustes |

Todo se aplica al momento. Con el ahorro de energía activado, los vídeos se quedan siempre quietos. La ventana y el menú
salen en español o en inglés, según el idioma de Windows.

## Qué hace en tu equipo

No carga nada en otros programas ni cambia ningún ajuste de Windows. Solo coloca una ventana detrás de los iconos del
escritorio; al cerrarse, o si falla, esa ventana desaparece y tu fondo está ahí, como estaba.

Nunca se conecta a Internet ni registra nada. Sus ajustes están en `HKCU\Software\WallpaperCuttlefish` y las copias ligeras,
en `%LOCALAPPDATA%\WallpaperCuttlefish`.

## Desinstalar

Desde *Configuración > Aplicaciones > Aplicaciones instaladas*. Pregunta si quieres borrar también las copias ligeras. Con
la versión portátil, desmarca *Arrancar con Windows*, elige *Salir* en el menú del icono y borra su carpeta y los dos sitios
de arriba.

## Límites conocidos

- Sin sonido, y sin fondos interactivos ni web: solo vídeos y GIF.
- Los vídeos HDR pierden su aspecto HDR.
- Un vídeo grabado con el móvil en vertical puede salir tumbado.
- Windows no trae decodificador de HEVC, el formato de muchos móviles. Para añadir uno de esos vídeos, instala *Extensiones
  de vídeo HEVC* desde Microsoft Store.
- Si otro programa mueve una ventana en segundo plano, la aplicación se entera con lo siguiente que hagas, no al instante.
- Microsoft no documenta cómo está montado el escritorio, así que una actualización de Windows puede cambiarlo. Lo peor que
  debería pasar es que veas tu fondo de siempre hasta que haya una versión nueva.

## Compilar

Con MinGW-w64 de [MSYS2](https://www.msys2.org/) (`pacman -S mingw-w64-x86_64-gcc`):

```bat
build.bat
```

`build.bat package` genera además el ZIP y, con [Inno Setup 6](https://jrsoftware.org/isinfo.php), el instalador. Al subir
una etiqueta `v1.2.3`, GitHub Actions genera los dos y publica la versión; la etiqueta debe coincidir con `src/version.h`.

Los detalles para quien quiera tocar el código están en el [README en inglés](README.md#building).

## Licencia

[MIT](LICENSE)

La demostración muestra escenas de [Big Buck Bunny](https://peach.blender.org/), © Blender Foundation,
[CC BY 3.0](https://creativecommons.org/licenses/by/3.0/deed.es).
