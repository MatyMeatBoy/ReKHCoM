# Crédito en la intro

«Port para R36H: MatyMeatBoy» y, debajo y más tenue, «Decompilación: Pheenoh y colaboradores». Pantalla propia en negro, unos 2 segundos, entre el segundo aviso legal y la portada. Cualquier botón la quita. Sale una vez por arranque, en el idioma del juego. No tapa ningún logo ni alarga la carga.

**Quitarlo sin recompilar:** `credito_intro=0` en `kh_com.ini` (carpeta del juego). Con `1`, o sin la línea, sale.

**Qué cambió**
- `port/src/port_ui.c`: `PortUiIntroCredit` (tiempo y botones) y `DrawIntroCredit` (textos).
- `src/title/mode_copyright2.c`: lo llama cuando la pantalla ya está en negro.
- `port/src/port_config.c`, `port/include/port/port.h` y `port_ui.h`: el ajuste `credito_intro`.

No se modifica ninguna imagen ni texto del juego: no hay original que restaurar. En las pruebas con teclas grabadas no sale, para no mover sus cuadros; `KHCOM_INTRO_CREDIT=1` lo muestra también ahí.

**Volver atrás del todo:** revertir el commit que añade este documento.

**Otros autores:** la decompilación es de [Pheenoh/khcom](https://github.com/Pheenoh/khcom) y sus colaboradores (CC0); se conserva también en `README.md`. El juego es de Square Enix, Jupiter y Disney: sus avisos no se tocan.
