# Stock Kyty is not touched
spotify-fm.so: src/spotify_fm.cpp src/phone.inl src/stb_image.h src/stb_truetype.h
	g++ -std=c++20 -O2 -fPIC -shared -fvisibility=hidden -fno-strict-aliasing -pthread -Wall -Wno-unused-function -Wno-unused-variable -o $@.new src/spotify_fm.cpp
	mv $@.new $@
