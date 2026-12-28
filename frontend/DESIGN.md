# The look of the page

LatencyEngine and [QuantBench](https://quantbench-one.vercel.app) are two volumes of one data book, the kind that chip makers print: same type and same rules, each with its own cover colour. The choice of the parts is explained in [decision 031](../docs/architecture/decisions/031-page-look.md).

## Rules

1. **One cover colour, and only on the cover.** Olive fills the band on top (`.cover` in [styles.css](src/styles.css)). Below it the page is ink on plain paper.
2. **Colour always means something.** Blue buys, red sells, amber is you, green is repaired and fine. The texts on the page name these colours, so they must not change.
3. **Colour is never alone.** A side also has a word or a direction, a state also has a text.
4. **One sheet, not many cards.** The simulator is one sheet, and thin lines part its fields. Numbers that belong together stand together.
5. **The wire is a timing diagram.** Each cable is a line, and a message is a pulse on it, as an engineer would draw it. A lost packet is a gap that you can see.

## Type

One family, Archivo, in three widths: 112% for the names of things (`broad`), 100% for reading, about 88% for tables and labels (`narrow`). Numbers are always tabular, so prices do not jump. Code is in Geist Mono.

## Small screens

The fields stand below each other and the order book shows fewer rows. The browser tests run as a computer and as a phone.
