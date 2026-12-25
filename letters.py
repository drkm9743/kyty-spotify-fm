#!/usr/bin/env python3
"""Takes the letters of the installed Spotify app for the phone app (they stay on this PC, in ~/.local/share/kyty-spotify-fm/letters).
Without them the phone app uses Noto. Needs python-fonttools."""
import ctypes, glob, io, os, sys, types, zipfile

class Decompressor:  # what fontTools asks of the brotli module, done by the system's library
    def process(self, data, output_buffer_limit):
        lib = ctypes.CDLL('libbrotlidec.so.1')
        out = ctypes.create_string_buffer(output_buffer_limit); n = ctypes.c_size_t(output_buffer_limit)
        self.done = lib.BrotliDecoderDecompress(ctypes.c_size_t(len(data)), data, ctypes.byref(n), out) == 1
        return out.raw[:n.value] if self.done else b''

    def is_finished(self): return self.done

try: import brotli
except ImportError:
    m = types.ModuleType('brotli'); m.Decompressor = Decompressor; m.error = ValueError; sys.modules['brotli'] = m
from fontTools.ttLib import TTFont

home = os.path.expanduser('~')
apps = [p for g in (home + '/.local/share/spotify-launcher/install/usr/share/spotify/Apps/xpui.spa', '/opt/spotify/Apps/xpui.spa', '/usr/share/spotify/Apps/xpui.spa') for p in glob.glob(g)]
if not apps: sys.exit('The Spotify app is not installed: the phone app will use Noto.')
z = zipfile.ZipFile(apps[0]); out = home + '/.local/share/kyty-spotify-fm/letters'; os.makedirs(out, exist_ok=True)
for name, to in (('SpotifyMixUI-Regular', 'regular'), ('SpotifyMixUI-Bold', 'bold'), ('SpotifyMixUITitle-Bold', 'title')):
    f = TTFont(io.BytesIO(z.read('fonts/' + name + '.woff2'))); f.flavor = None; f.save(out + '/.new'); os.replace(out + '/.new', out + '/' + to + '.ttf')
    print(to, f['maxp'].numGlyphs, 'glyphs', 'CFF' if 'CFF ' in f else 'TrueType')
