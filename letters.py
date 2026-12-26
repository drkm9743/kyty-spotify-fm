#!/usr/bin/env python3
"""Takes the letters of the installed Spotify app for the phone app (they stay on this PC, in the folder "letters" beside this file).
Without them the phone app uses Noto. Needs fonttools and brotli: py -m pip install fonttools brotli"""
import io, os, sys, zipfile
from fontTools.ttLib import TTFont

apps = [p for p in (os.path.expandvars(v + r'\Spotify\Apps\xpui.spa') for v in ('%APPDATA%', '%LOCALAPPDATA%')) if os.path.exists(p)]
if not apps: sys.exit('The Spotify app from spotify.com is not installed (the one of the Microsoft Store keeps its files closed): the phone app will use Noto.')
z = zipfile.ZipFile(apps[0]); out = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'letters'); os.makedirs(out, exist_ok=True)
for name, to in (('SpotifyMixUI-Regular', 'regular'), ('SpotifyMixUI-Bold', 'bold'), ('SpotifyMixUITitle-Bold', 'title')):
    f = TTFont(io.BytesIO(z.read('fonts/' + name + '.woff2'))); f.flavor = None; f.save(os.path.join(out, '.new')); os.replace(os.path.join(out, '.new'), os.path.join(out, to + '.ttf'))
    print(to, f['maxp'].numGlyphs, 'glyphs')
