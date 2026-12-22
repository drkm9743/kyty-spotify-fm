# make: compila el mod. El Kyty instalado no se toca.
spotify-fm.so: src/spotify_fm.cpp src/stb_image.h
	g++ -std=c++20 -O2 -fPIC -shared -fvisibility=hidden -fno-strict-aliasing -pthread -Wall -Wno-unused-function -Wno-unused-variable -o $@.new src/spotify_fm.cpp
	mv $@.new $@
