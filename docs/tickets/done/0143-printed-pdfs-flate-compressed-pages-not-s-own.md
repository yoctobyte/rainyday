---
id: 0143
type: feature
area: dev
prio: 40
parent: 
blocked-by:
owner:
created: 2026-12-13
summary: Printed PDFs (0137) carry each page as an RGB image under RunLengthDecode: a blank A4 page at 300 dpi is ~400 KB, a few text pages several MB. NOT links no zlib (PXX links its own objects only), so NOT gets its own deflate encoder (LZ77 + dynamic Huffman, zlib format) and the images use /FlateDecode with PNG row predictors. Done when ntprint, ntgdiprint and apps-check's sumatrapdf-print pass on the Flate PDFs, a host unit test checks the encoder's output against zlib's inflate over varied inputs, and the sizes are written down against RunLength's.
---

# 0143 Printed PDFs: Flate-compressed pages (NOT's own deflate)

What and why.

Done when: 

## Log

- 2026-12-13: opened.
- 2026-12-13: Done. not/nt_deflate.c, NOT's own deflate (LZ77 over a 32 KiB window with hash chains, dynamic Huffman blocks of 32768 tokens, length-limited by halving counts; zlib format, Adler-32), about 330 lines; nt_print.c's pages are PNG-filtered rows (per row the least of None, Sub, Up, Paeth by signed sum; /Predictor 15) under /FlateDecode. tools/deflate-check.sh (host): 12 inputs (empty, 1-3 bytes, 1 MiB random, 5 MiB zeros, text, a page-like image, mixtures, periods across the window's size), each fed in pieces of three random size patterns, all inflate exactly with zlib; sizes within ~5% of zlib -6 (page image 5.76 MB -> 141 KB, zlib 135 KB). A4 at 300 dpi: a blank page 415 KB -> 34 KB; a three-page test document 6.3 MB -> 1.1 MB, page 1 rendered by pdftoppm identical to RunLength's. Cost: ~1.4 s a page on dense random dots (0.2 s before); text is lighter. ntgdiprint PASS (PDF 81780 bytes), ntprint PASS, suite PASS (NOT built by PXX with it), apps-check sumatrapdf-print PASS (1992 red, 79 dark) and 7zipmsi PASS.
- 2026-12-13: open -> done.
