@echo off
rem "GTA VI" como altavoz de Spotify, con Soloist, el programa de Spotify para eso (hace falta Premium para crear la clave).
rem   speaker.cmd setup    lo descarga, guarda tu clave y lo empareja (solo una vez, con el juego cerrado)
rem   speaker.cmd pair     lo empareja otra vez, por ejemplo con otra cuenta
rem   speaker.cmd update   la version mas nueva (cada una caduca a los 90 dias; el menu tambien la renueva solo)
setlocal
chcp 65001 >nul
set "NAME=GTA VI"
if exist "%~dp0settings.txt" for /f "usebackq tokens=1,* delims==" %%a in ("%~dp0settings.txt") do if "%%a"=="SPEAKER_NAME" set "NAME=%%b"
set "BASE=%LOCALAPPDATA%\SpotifyFM"
set "BIN=%BASE%\soloist.exe"
set "DATA=%BASE%\data"
set "CACHE=%BASE%\cache"
set "URL=https://soloist-builds.spotifycdn.com/soloist_release_windows_x86_64.zip"
if not exist "%BASE%" mkdir "%BASE%"
if /i "%~1"=="update" goto actualizar
tasklist /fi "imagename eq soloist.exe" 2>nul | find /i "soloist.exe" >nul && (
	echo Cierra antes el juego.
	goto fin
)
if /i "%~1"=="pair" if exist "%BIN%" goto emparejar
if not exist "%BIN%" (
	echo Descargando Soloist de Spotify...
	call :descargar || (
		echo No se ha podido descargar.
		goto fin
	)
)
if not exist "%DATA%" mkdir "%DATA%"
if not exist "%CACHE%" mkdir "%CACHE%"
echo.
echo Crea tu clave en https://developer.spotify.com/dashboard, apartado "Spotify Soloist API Key" (con cuenta Premium^).
echo Pégala aquí y pulsa Intro; no se verá al escribir. Es personal: no se la des a nadie.
"%BIN%" setup-api-key --data-dir "%DATA%" || goto fin

:emparejar
del "%BASE%\paired" 2>nul
echo.
echo Si Windows pregunta por el cortafuegos, dale a Permitir: tu móvil tiene que ver este PC.
echo Abre Spotify en el móvil o en otro PC de tu red, toca el icono de dispositivos y elige "%NAME%".
echo Esperando... (Ctrl+C para cancelar)
"%BIN%" -n "%NAME%" --data-dir "%DATA%" --cache-dir "%CACHE%" --pair >"%BASE%\pair.log" 2>&1
if errorlevel 1 (
	echo No se ha podido emparejar:
	type "%BASE%\pair.log"
	goto fin
)
echo si>"%BASE%\paired"
echo Emparejado. Ahora pon SOURCE=speaker en settings.txt, en esta misma carpeta.

:fin
echo.
pause
exit /b

:actualizar
call :descargar
exit /b

:descargar
set "NUEVO=%BASE%\nuevo"
rd /s /q "%NUEVO%" 2>nul
mkdir "%NUEVO%"
"%SystemRoot%\System32\curl.exe" -fsSL --max-time 170 -o "%NUEVO%\s.zip" "%URL%" || exit /b 1
"%SystemRoot%\System32\tar.exe" -xf "%NUEVO%\s.zip" -C "%NUEVO%" soloist.exe || exit /b 1
"%NUEVO%\soloist.exe" --version || exit /b 1
move /y "%NUEVO%\soloist.exe" "%BIN%" >nul || exit /b 1
rd /s /q "%NUEVO%" 2>nul
exit /b 0
