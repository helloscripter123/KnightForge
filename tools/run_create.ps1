$ErrorActionPreference = 'Stop'
$env:PATH = "D:\Swift\Runtimes\6.4.1\usr\bin;D:\msys64\clang64\bin;D:\msys64\ucrt64\bin;D:\KimiData\run;$env:PATH"
$env:TEMP = "D:\KimiData\temp"
$env:TMP = "D:\KimiData\temp"
$env:SDKROOT = "D:\Swift\Platforms\6.4.1\Windows.platform\Developer\SDKs\Windows.sdk\"
$a = @(
  'create',
  '--catalog', 'D:\KimiData\real\LightTouchMac\LightTouchMac\Resources\firmware-catalog.json',
  '--id', 'n42ap-14G61',
  '--ipsw', 'D:\KimiData\iphone5-10.3.4.ipsw',
  '--out', 'D:\KimiData\device',
  '--guest-tools', 'D:\KimiData\run\guest-tools',
  '--helper', 'D:\KimiData\run\LightTouchDevice.exe',
  '--cache', 'D:\KimiData\cache'
)
$p = Start-Process -FilePath 'D:\KimiData\run\firmwarekit.exe' -ArgumentList $a -RedirectStandardOutput 'D:\KimiData\tools\fk_out.log' -RedirectStandardError 'D:\KimiData\tools\fk_err.log' -NoNewWindow -PassThru -Wait
"FIRMWAREKIT_EXIT=$($p.ExitCode)"
