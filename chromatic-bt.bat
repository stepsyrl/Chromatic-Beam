@echo off
rem Start this. Without anything behind it, it guides you.
set "PY=python"
where py >nul 2>nul && set "PY=py -3"
%PY% -c "import sys; sys.exit(sys.version_info < (3, 12))" >nul 2>nul || (echo This needs Python 3.12 or newer: https://www.python.org/downloads/ & pause & exit /b 1)
%PY% -X utf8 "%~dp0tool\chromatic_bt.py" %*
set "R=%ERRORLEVEL%"
if "%~1"=="" pause
exit /b %R%
