@echo off
setlocal
chcp 65001 >nul
echo Smart Remote - latest 20 feedback messages on SSH host "aliyun"
ssh.exe -t -o ConnectTimeout=12 -o StrictHostKeyChecking=yes -o UpdateHostKeys=no -o ClearAllForwardings=yes aliyun "sudo -u smartremote python3 /opt/smartremote/feedback.py"
set "result=%errorlevel%"
if not "%result%"=="0" echo Could not read feedback. Check the SSH alias, server version and permissions.
pause
exit /b %result%
