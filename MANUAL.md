# Esporas para Melon

Este firmware convierte el Melon en un instrumento con dieciséis sonidos de Esporas: cuerdas pulsadas, percusiones afinadas, barras de metal y de madera y cuencos. Cada golpe toca una nota, y las notas anteriores siguen sonando mientras se apagan. Pueden sonar hasta cuatro notas a la vez.

## Controles

| Control | Qué hace |
|---|---|
| **IN1** | Toca una nota. |
| **IN2** | En los sonidos con dos instrumentos toca el segundo, con la misma fuerza y el mismo volumen que IN1 (ver la tabla de sonidos). En los demás toca una nota acentuada: más fuerte y más brillante. |
| **P3 + CV** | La nota. El CV toca melodías (1V/oct) y P3 transpone. |
| **P1** | La fuerza del golpe, sobre todo como timbre: a la izquierda suave y oscuro, a la derecha brillante y con más ataque. El volumen cambia poco, unos 3 dB en todo el recorrido. |
| **P2** | El largo de las notas. A la izquierda muy cortas, a la derecha largas. Cambia también las notas que ya están sonando. En el pizzicato, el mínimo es de unos 100 ms. |
| **Botón corto** (menos de 2 segundos) | Pasa al sonido siguiente. El cambio ocurre 300 ms después de soltar, para dejar espacio al doble click. |
| **Botón largo** (2 segundos o más) | Vuelve al sonido anterior. Desde los 2 segundos el LED se pone blanco suave. |
| **Botón apretado y P3** | Elige la escala del sonido actual (ver Escalas). |
| **Doble click, con la segunda pulsación apretada, y P3** | Elige la tónica de todo el módulo (ver Escalas). |
| **OUT** | Salida de audio. |

La nota y la fuerza se toman en el momento de cada golpe.

## Sonidos

| # | Sonido | Con IN2 | Escala |
|---|---|---|---|
| 1 | Handpan | Handpan con gu (más grave y resonante) | Kurd |
| 2 | Gamelán | Campanas de Bali | Slendro |
| 3 | Balafón | Golpe acentuado | Equiheptatónica |
| 4 | Likembé | Golpe acentuado | Mayor |
| 5 | Sanza | Golpe acentuado; aparece el zumbido de la membrana | Equiheptatónica |
| 6 | Mbira | Golpe acentuado; las latitas suenan siempre, más fuertes y más largas | Mayor |
| 7 | Ronroco | Charango (una octava arriba) | Pentatónica menor |
| 8 | Kora | Golpe acentuado | Mayor |
| 9 | Koto | La nota sube un semitono y vuelve | Hirajoshi |
| 10 | Guitarrón | Diablitos | Mayor |
| 11 | Pizzicato | Golpe acentuado | Menor |
| 12 | Santur | Golpe acentuado | Shur |
| 13 | Metal (barra de latón) | Golpe acentuado | Pentatónica menor |
| 14 | Madera (barra) | Golpe acentuado | Pentatónica mayor |
| 15 | Marimba de Oaxaca | Golpe acentuado | Mayor |
| 16 | Cuencos | Golpe acentuado | Pentatónica mayor |

Los sonidos 13 a 15 usan un banco de resonadores basado en Rings, de Mutable Instruments (Emilie Gillet, licencia MIT). Sus escalas son provisorias. El sonido 16 son cuencos tibetanos: cada modo suena como un par de frecuencias casi iguales y por eso la nota se mueve con un batido lento.

Después del sonido 16 viene el 1, y antes del 1 está el 16.

## IN1 e IN2 al mismo tiempo

Si IN1 e IN2 llegan juntos suenan dos notas, una de cada entrada. En el gamelán y el guitarrón la nota de IN2 entra 18 ms después, como un rasgueo. En los demás sonidos llegan juntas.

Un ejemplo con un divisor de clock: la salida rápida a IN1 y la lenta a IN2. Así algunas notas se doblan con el segundo instrumento.

## Escalas

Cada instrumento tiene su escala, la misma que usa en Esporas. Las notas que llegan por CV se ajustan a esa escala. Algunas escalas, como slendro, equiheptatónica y shur, tienen notas que no existen en el piano.

### Elegir la escala

Con el botón apretado, se gira P3 y la posición del pote elige entre 11 opciones. Las notas que suenan en ese momento ya usan la opción elegida, y cada vez que P3 pasa a otra opción se oye una subida corta de esa escala. Al soltar el botón queda guardada para ese sonido. Cada sonido conserva su propia elección.

| Posición de P3 (de izquierda a derecha) | Opción |
|---|---|
| 1 | La escala propia del sonido (la de fábrica) |
| 2 | Mayor |
| 3 | Menor natural |
| 4 | Pentatónica mayor |
| 5 | Pentatónica menor |
| 6 | Hirajoshi |
| 7 | Shur |
| 8 | Slendro |
| 9 | Equiheptatónica |
| 10 | Cromática: las notas se ajustan a los semitonos (todas las notas del piano) |
| 11 | Libre: las notas siguen el CV sin ajuste, con cualquier altura intermedia. Sirve para deslizar la altura o para afinaciones propias |

La selección empieza cuando P3 se mueve un poco con el botón apretado. Una pulsación que no mueve P3 sigue siendo un cambio de sonido. Si hay un cable de CV conectado, el voltaje se suma a P3 y también mueve la selección: para elegir conviene dejar el CV quieto o desconectarlo.

### Elegir la tónica

La tónica es la nota de partida de las escalas (Do, Do#, Re… hasta Si). Vale para todo el módulo. Se hace un doble click (dos pulsaciones con menos de 300 ms entre ellas), se deja apretada la segunda y se gira P3, que elige entre las 12 tónicas. Se oye una subida corta de la escala actual desde la tónica nueva. Si P3 no se mueve, la tónica queda como estaba. Solo afecta a los modos de escala: en cromática y libre no tiene efecto.

## Cómo suena cada golpe

### Notas a la vez

| Situación | Qué pasa |
|---|---|
| Hasta 4 notas | Cada nota sigue sonando hasta el final de su cola. |
| Llega una quinta nota | La nota más antigua se apaga con un fundido de unos 3,5 ms. |
| Golpes muy rápidos | Si el módulo no alcanza a preparar la nota, ese golpe no suena. Con ritmos normales casi no ocurre. |

### Rasgueo dentro de un golpe

| Sonido | Cómo entran las cuerdas |
|---|---|
| Ronroco | La segunda cuerda del par entra 1,5 ms después. |
| Guitarrón | Tres cuerdas al unísono entre 0 y 9 ms, las octavas entre 13 y 22 ms y una cuerda más aguda hacia los 24 ms. |
| Diablitos | Cuatro cuerdas (nota, octava, quinta arriba y dos octavas), una cada 10 ms. |
| Los demás | Todas las cuerdas o modos entran juntos. |

### Variación orgánica

En todos los sonidos, cada golpe cambia un poco, así dos golpes iguales no suenan idénticos.

| Qué varía | Cuánto |
|---|---|
| Fuerza del golpe (timbre) | ±8 % |
| Nivel | 0 a −2 dB |
| Balance de armónicos o parciales | ±20 % |
| Punto de pulsación (cuerdas) | ±6 % |
| Uña o yema, ruido del ataque (cuerdas) | ±25 % |
| Momento de entrada | 0 a 3 ms de retraso |

Los retrasos del rasgueo se suman a este momento de entrada.

## LED

Cada sonido tiene su color: handpan cian, gamelán magenta, balafón verde, likembé amarillo, sanza café, mbira gris, ronroco ámbar, kora rojo, koto violeta, guitarrón azul, pizzicato menta, santur blanco, metal latón, madera café, marimba de Oaxaca terracota, cuencos bronce. El LED se ilumina con cada golpe.

## Memoria

El módulo recuerda el sonido y el modo de afinación al apagarlo.

## Cargar el firmware

1. Saca el Melon del rack o desconecta su alimentación. No conectes USB y rack al mismo tiempo.
2. Mantén apretado el botón **B** de la placa y conecta el cable USB al computador.
3. Aparece un disco nuevo. Copia ahí el archivo `esporas.uf2`.
4. La placa se reinicia sola con el firmware nuevo.

## Créditos

Sonidos del banco de Esporas, de Joaquín Contreras Soto. Módulo Melon de wgd modular, basado en el MOD2 de HAGIWO. La salida de audio parte del firmware String Mouth, de s0ca.
