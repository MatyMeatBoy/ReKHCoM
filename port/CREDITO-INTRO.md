# Crédito en la portada

«R36S Port by MatyMeatBoy», igual en todos los idiomas, fijo en la franja blanca bajo PRESS START, con el granate de la barra del título. Debajo de «DEVELOPED BY SQUARE ENIX / Jupiter», en su mismo gris, el autor de la decompilación (Pheenoh). Forman parte de la portada: aparecen con el logo y se van con su mismo fundido, sin recuadro ni movimiento y sin alargar el arranque. El primero sigue en el menú de la portada; el segundo se va con el logo.

Sin letras HD (apagadas, o la versión japonesa sin fuente japonesa) esa franja puede quedar negra o cortada: entonces «R36S Port by MatyMeatBoy» ocupa la línea bajo «DEVELOPED BY», y el autor de la decompilación queda en `README.md`.

Solo sale en la versión de la R36S (`KHCOM_FIXED_480P=1`, 640x480), la única con esa franja.

**Quitarlo sin recompilar:** `credito_intro=0` en `kh_com.ini` (carpeta del juego). Con `1`, o sin la línea, sale.

**Qué cambió**
- `port/src/port_ui.c`: `PortUiTitleCredit` (cuándo) y `DrawTitleCredit` (textos, sitio y colores).
- `src/title/mode_title.c`: lo pide en cada cuadro desde que aparece el logo.
- `port/src/port_config.c`, `port/include/port/port.h` y `port_ui.h`: el ajuste `credito_intro`.

Sustituye a la pantalla de 2 segundos de la v3.1.3, que ya no existe. No se modifica ninguna imagen ni texto del juego: no hay original que restaurar. Si sale el aviso de partida dañada, ocupa la línea bajo «DEVELOPED BY» mientras dura.

**Otros autores:** la decompilación es de [Pheenoh/khcom](https://github.com/Pheenoh/khcom) y sus colaboradores (CC0); se conserva también en `README.md`. El juego es de Square Enix, Jupiter y Disney: sus avisos no se tocan.
