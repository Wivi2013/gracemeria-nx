@echo off
setlocal
call "%~dp0pc_env.bat" || exit /b 1
python "%~dp0ppc_tests\build_ppc_tests.py" %* || (echo build_ppc_tests failed: the reason is above. & exit /b 1)
echo build_ppc_tests finished: out\ppc_tests\renut_ppc_tests.nro
