#!/usr/bin/env python3
"""Builds the single-file WaveStem page.

  web/dist/WaveStem.html  the stand-alone browser version (models run in the page)
  ui/index.html           the same file, embedded in the plugin (native engine, see PLUGIN in app.html)

The output is pure ASCII (non-ASCII characters are escaped), as old WebViews mis-decode UTF-8.
"""
import pathlib, re

here = pathlib.Path(__file__).resolve().parent
V = here / 'vendor'

worker = (here / 'worker.js').read_text()
worker = worker.replace('/*DSP*/', (V / 'dsp.js').read_text()).replace('/*APPLY*/', (V / 'apply.js').read_text()).replace('/*DFGLUE*/', (V / 'df_glue.js').read_text())
assert '</script' not in worker.lower()
html = (here / 'app.html').read_text().replace('/*WORKER*/', worker).replace('/*VOICE*/', (here / 'voice.js').read_text())


def ascii_only(doc):
    # inside <script> and <style>: \uXXXX (JS) / \XXXXXX (CSS) escapes; elsewhere: HTML entities
    out, pos = [], 0
    for m in re.finditer(r'(<script\b[^>]*>)(.*?)(</script>)|(<style\b[^>]*>)(.*?)(</style>)', doc, flags=re.S):
        out.append(re.sub(r'[^\x00-\x7f]', lambda c: '&#x%x;' % ord(c.group()), doc[pos:m.start()]))
        if m.group(1):
            body = re.sub(r'[^\x00-\x7f]', lambda c: '\\u%04x' % ord(c.group()) if ord(c.group()) < 0x10000 else '', m.group(2))
            out.append(m.group(1) + body + m.group(3))
        else:
            body = re.sub(r'[^\x00-\x7f]', lambda c: '\\%06x' % ord(c.group()), m.group(5))
            out.append(m.group(4) + body + m.group(6))
        pos = m.end()
    out.append(re.sub(r'[^\x00-\x7f]', lambda c: '&#x%x;' % ord(c.group()), doc[pos:]))
    return ''.join(out)


html = ascii_only(html)
assert all(ord(c) < 128 for c in html)
for bad in ('color-mix(', ':has(', 'structuredClone', '.at(-'):
    assert bad not in html, bad
(here / 'dist').mkdir(exist_ok=True)
(here / 'dist' / 'WaveStem.html').write_text(html)
(here.parent / 'ui').mkdir(exist_ok=True)
(here.parent / 'ui' / 'index.html').write_text(html)
print('ok', len(html))
