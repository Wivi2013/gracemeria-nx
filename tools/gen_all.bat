@echo off
call "%~dp0pc_env.bat" || exit /b 1
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0codegen.ps1" || exit /b 1
python "%~dp0post_codegen.py" || exit /b 1
