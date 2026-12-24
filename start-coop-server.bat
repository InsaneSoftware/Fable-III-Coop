@echo off
rem Starts the co-op server. Leave this window open while playing.
rem Friends outside your network need TCP and UDP port 31003 forwarded to this PC.
title Fable 3 co-op server
"%~dp0bin\f3server.exe" 31003
pause
