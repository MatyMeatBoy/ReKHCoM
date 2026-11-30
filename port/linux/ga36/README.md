# ReKHCoM para GA36 Allwinner

Este ZIP manual usa Linux ARMv7 hard-float y el framebuffer de la consola. Apunta a la GA36-MB con Allwinner A33 y al mismo mínimo de CPU en las variantes A23. La inscripción exterior y la revisión impresa en la placa pueden compartirse entre variantes. El paquete para R36S RK3326 usa AArch64 y tiene su propio launcher. [GA36-MB V1.2 BSP](https://github.com/ricardomm7/ga36-bsp) · [goodluckOS](https://github.com/CodeZombie/goodluckOS)

## Instalación

1. Extrae el ZIP en la carpeta `ports` que ya usa el frontend de tu firmware. En EmuELEC suele ser `/storage/roms/ports`. Deja `ReKHCoM GA36.sh` junto a `rekhcomga36/`.
2. Copia tu propio volcado GBA europeo, estadounidense o japonés a `rekhcomga36/roms/`.
3. Abre **ReKHCoM GA36** en **Ports** si tu firmware muestra scripts. Por terminal también puedes ejecutar `sh '/ruta/ports/ReKHCoM GA36.sh'` y añadir `--region eu`, `us` o `jp`.

El juego busca `/dev/fb0` con acceso de lectura y escritura. Las opciones de inicio usan relación 4:3, zoom 2× y filtro de punto para el área extendida. Usa **Start + Select** para abrir las opciones y selecciona **Salir**. Si tu firmware necesita un mapeo SDL específico, coloca `gamecontrollerdb.txt` en `rekhcomga36/` o usa `SDL_GAMECONTROLLERCONFIG_FILE`. Las preferencias, partidas y `ReKHCoM.log` quedan dentro de esa carpeta.

El paquete usa su propio loader ARM y SDL3. Las notas de glibc declaran ABI de kernel Linux 3.2.0. El firmware de fábrica documentado usa sunxi 3.4.39. Arranque en emulación y auditoría de ABI verifican la compilación, mientras que acceso a framebuffer, orientación, mandos, audio y rendimiento quedan sujetos a la consola y su firmware. La instalación sólo introduce archivos del juego en `ports`.

## Arte HD a la medida de la pantalla

La pantalla de 640x480 dibuja el juego a 8/3 píxeles por píxel de GBA. El paquete trae el arte del título HD ya reducido a ese tamaño, una sola vez y con Lanczos, al empaquetar. Así la consola no decodifica ni reduce el arte de 1080p en cada carga.

Para usar el HD importado de tu copia, primero impórtalo en el PC con el lanzador o con `khhd_import.py`. Después conviértelo:

```sh
python port/tools/handheld_hd.py <carpeta de datos importada> <carpeta nueva>
```

La herramienta deja en `<carpeta nueva>/hd` los sprites con los tamaños medidos en la GA36 (`port/data/hd_handheld_sizes.tsv`). Los demás sprites quedan a un tercio de su tamaño. Los `.lad` y la música se copian sin cambios. Las películas no se incluyen, porque estas builds de Linux no reproducen las películas HD. Copia esa carpeta `hd` en la carpeta del juego de la consola.

## Compilación

Prepara `linux/armhf` con el sysroot, SDL3 y FreeType de Linux del proyecto y pon tus volcados verificados en el checkout para generar los ejecutables regionales. Ejecuta desde la raíz del repositorio.

```sh
python port/tools/build_linux.py --arch armhf --versions eu us jp --jobs 1
python port/linux/ga36/package.py build/ReKHCoM-ga36-armhf-alpha.zip
```

El juego dibuja con los cuatro núcleos de la A33 por defecto. Todas las builds de
Linux incluyen los hilos del PPU y usan todos los núcleos sin variables.
Para la build de GA36 añade `--armhf-ppu-a7` a `build_linux.py`.
`KHCOM_PPU_THREADS=1` y `KHCOM_PPU_INNER=0` sirven solo para comparar.
`KHCOM_PPU_VERIFY=1` vuelve a dibujar en serie y registra diferencias, así
que se usa en una pasada separada del benchmark. El log muestra
`ppu: 4 cores for the rows beyond the picture` al arrancar.

El instalador y el juego aceptan `SDL_AUDIO_DRIVER` y `KHCOM_FBDEV` para diagnósticos. `KHCOM_FBDEV` vacío habilita la prueba sin framebuffer junto a un driver SDL apropiado. Conserva el log de una sesión, el firmware, el nombre del dispositivo de entrada y el resultado de la prueba física al comparar rendimiento. [Opti36S](https://github.com/MatyMeatBoy/Opti36S)
