@echo off
rem Same as conan-create-all.sh, see there.

setlocal
cd /d "%~dp0"

if not defined CONAN_DEFAULT_PROFILE (
    conan profile detect --exist-ok
    if errorlevel 1 exit /b 1
    set CONAN_DEFAULT_PROFILE=default
)

for /d %%R in (recipes\*) do (
    conan export "%%R"
    if errorlevel 1 exit /b 1
)

conan install . --output-folder=conan-deps --build=missing -pr:a "%CONAN_DEFAULT_PROFILE%" -pr:a cmake/conan-profile %*
exit /b %errorlevel%
