# Test fonts

`Inconsolata-NormalWidthStandIn.ttf` stands in for an Inconsolata the user
installed: the bundled Inconsolata SemiExpanded
(`resources/fonts/Inconsolata-SemiExpanded.ttf`) cut down to ASCII letters,
with normal width (OS/2 width class 5, every advance 500 units, as
Inconsolata's normal cut) and the style name "Regular". It is a Modified
Version of Inconsolata under the SIL Open Font License 1.1
(`resources/fonts/Inconsolata-OFL.txt`; Inconsolata has no Reserved Font
Name). It is only loaded by `tests/test_theme.cpp` and is not shipped.

Made with fontTools 4.69 from a script along these lines: subset to
`A-Za-z` and space (all name records kept, no layout features, no hinting),
set every `hmtx` advance and `OS/2.xAvgCharWidth` to 500,
`OS/2.usWidthClass` to 5, and name records 1/2/3/4/6 (Windows platform) to
"Inconsolata", "Regular", "Inconsolata;test stand-in", "Inconsolata Regular
(test stand-in)", "Inconsolata-TestStandIn"; records 16, 17, 21, 22 and the
Macintosh platform's removed.
