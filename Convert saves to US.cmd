@echo off
rem Copies your European saves (saves\card1.mcd, card2.mcd) for the US release into
rem saves-us\. Your cards in saves\ are not changed. Double-click it, or run it from here.
rem An existing card in saves-us\ is never overwritten: move it away first.
cd /d "%~dp0"
set PY=
if exist .venv\Scripts\python.exe set PY=.venv\Scripts\python.exe
if not defined PY (py -3 -c "pass" >nul 2>&1 && set PY=py -3)
if not defined PY (python -c "pass" >nul 2>&1 && set PY=python)
if not defined PY (echo Python 3 is needed: https://www.python.org/downloads/ & goto end)
if not exist saves-us mkdir saves-us
for %%c in (card1 card2) do (
    if not exist saves\%%c.mcd (
        echo saves\%%c.mcd: not there, skipped
    ) else if exist saves-us\%%c.mcd (
        echo saves-us\%%c.mcd already exists: move it away to convert again
    ) else (
        %PY% -I tools\convert_saves.py us saves\%%c.mcd saves-us\%%c.mcd
    )
)
:end
echo.
pause
