@echo off
rem RecompLauncher (recomplauncher.json) runs this for its setup step and for Play:
rem   RecompLauncher.cmd --prepare --game=DISC --dir=FOLDER   build the game into FOLDER, progress lines on stdout
rem   RecompLauncher.cmd --play --dir=FOLDER                   start FOLDER\Rugrats.exe, return its exit code
rem The bundled console Python, so the output reaches the launcher. Players start RugratsLauncher.exe instead.
"%~dp0python\python.exe" -I "%~dp0recomp\launcher.py" %*
exit /b %errorlevel%
