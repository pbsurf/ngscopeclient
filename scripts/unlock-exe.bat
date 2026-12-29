@echo off
rem Gets a running program out of the way so a new version can be linked: Windows doesn't allow a running .exe to be
rem overwritten, but it can be renamed. Does nothing if it isn't running, so incremental linking still works.
rem The renamed ones (name.old-N.exe) are deleted by a later link, once they're no longer running.
rem Usage: scripts\unlock-exe.bat <file.exe>   (the build does this before linking ngscopeclient.exe)
setlocal
del /q "%~dpn1.old-*.exe" >nul 2>&1
if not exist "%~1" exit /b 0

rem Appending nothing doesn't change the file, but fails if it can't be written to
2>nul (>>"%~1" type nul) && exit /b 0

for /l %%N in (1,1,20) do if not exist "%~dpn1.old-%%N.exe" (
	ren "%~1" "%~n1.old-%%N.exe" && echo %~nx1 is in use, renamed it to %~n1.old-%%N.exe
	exit /b 0
)
exit /b 0
