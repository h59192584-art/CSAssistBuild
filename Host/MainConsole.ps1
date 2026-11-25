#requires -Version 5.1
# CSAssist V1.25 Host GUI - source-controlled alongside the native C++ core.
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing
[Windows.Forms.Application]::EnableVisualStyles()
$root=Split-Path -Parent $MyInvocation.MyCommand.Path
$exe=Join-Path $root 'WGCMonitorROI.exe'
$cfgPath=Join-Path $root 'dual_config.json'
$defaults=[ordered]@{receiver_ip='192.168.77.2';port=46792;roi=416;capture='monitor';buffers=2;backend='openvino';requests=1;preview=$true;hotkey='mouse-right';hotkey_mode='hold';crosshair_enabled=$false;output_mode='udp';makcu_port='COM5';makcu_baud='auto';kp_x='0.12';ki_x='0';kd_x='0';kp_y='0.12';ki_y='0';kd_y='0';deadzone='1.5';max_move='0';smooth='0.45';confidence='0.35';head_y='0.5';body_y='0.3';enable_head=$true;enable_body=$true;head_priority='1';body_priority='2'}
try{$cfg=Get-Content $cfgPath -Raw -Encoding UTF8|ConvertFrom-Json}catch{$cfg=[pscustomobject]$defaults}
foreach($k in $defaults.Keys){if($null -eq $cfg.$k){$cfg|Add-Member -NotePropertyName $k -NotePropertyValue $defaults[$k] -Force}}
$script:child=$null;$script:started=[datetime]::MinValue
function L($p,$t,$x,$y,$w=100){$a=New-Object Windows.Forms.Label;$a.Text=$t;$a.SetBounds($x,$y,$w,24);$p.Controls.Add($a);return $a}
function T($p,$v,$x,$y,$w=70){$a=New-Object Windows.Forms.TextBox;$a.Text=[string]$v;$a.SetBounds($x,$y,$w,26);$p.Controls.Add($a);return $a}
function C($p,$t,$v,$x,$y,$w=180){$a=New-Object Windows.Forms.CheckBox;$a.Text=$t;$a.Checked=[bool]$v;$a.SetBounds($x,$y,$w,25);$p.Controls.Add($a);return $a}
function S($p,$items,$v,$x,$y,$w=100){$a=New-Object Windows.Forms.ComboBox;$a.SetBounds($x,$y,$w,26);$a.DropDownStyle='DropDownList';[void]$a.Items.AddRange($items);$i=$a.Items.IndexOf([string]$v);if($i -lt 0){$i=0};$a.SelectedIndex=$i;$p.Controls.Add($a);return $a}
function SF($p,$items,$v,$x,$y,$w=150){$a=New-Object Windows.Forms.ComboBox;$a.SetBounds($x,$y,$w,26);$a.DropDownStyle='DropDown';[void]$a.Items.AddRange($items);$a.Text=[string]$v;$p.Controls.Add($a);return $a}
function N($b,$name,$min,$max){$v=0.0;if(-not[double]::TryParse($b.Text,[Globalization.NumberStyles]::Float,[Globalization.CultureInfo]::InvariantCulture,[ref]$v)-or[double]::IsNaN($v)-or[double]::IsInfinity($v)-or$v-lt$min-or$v-gt$max){throw "$name 必须是 $min 到 $max 之间的有限数字"};return $v}
function Stop-Core{
 if($script:child){try{if(-not$script:child.HasExited){& "$env:SystemRoot\System32\taskkill.exe" /PID $script:child.Id /T /F 2>$null|Out-Null;[void]$script:child.WaitForExit(1500)}}catch{}}
 $script:child=$null
 try{$full=[IO.Path]::GetFullPath($exe);Get-CimInstance Win32_Process -Filter "Name='WGCMonitorROI.exe'" -ErrorAction SilentlyContinue|ForEach-Object{try{if($_.ExecutablePath -and [IO.Path]::GetFullPath($_.ExecutablePath)-ieq$full){& "$env:SystemRoot\System32\taskkill.exe" /PID $_.ProcessId /T /F 2>$null|Out-Null}}catch{}}}catch{}
}
function Save-Cfg{
 $o=[ordered]@{receiver_ip=$ip.Text;port=[int]$port.Text;roi=[int]$roi.SelectedItem;capture=[string]$capture.SelectedItem;buffers=[int]$buffers.SelectedItem;backend=[string]$backend.SelectedItem;requests=[int]$requests.SelectedItem;preview=[bool]$preview.Checked;kp_x=$kpx.Text;ki_x=$kix.Text;kd_x=$kdx.Text;kp_y=$kpy.Text;ki_y=$kiy.Text;kd_y=$kdy.Text;deadzone=$dead.Text;max_move=$maxMove.Text;smooth=$smooth.Text;confidence=$confidence.Text;head_y=$headY.Text;body_y=$bodyY.Text;enable_head=[bool]$head.Checked;enable_body=[bool]$body.Checked;head_priority=$headPriority.Text;body_priority=$bodyPriority.Text;hotkey=[string]$hotkey.Text;hotkey_mode=[string]$hotkeyMode.SelectedItem;crosshair_enabled=[bool]$crosshair.Checked;output_mode=[string]$outputMode.SelectedItem;makcu_port=$makcuPort.Text;makcu_baud=[string]$makcuBaud.SelectedItem}
 ($o|ConvertTo-Json -Depth 4)|Set-Content -LiteralPath $cfgPath -Encoding UTF8
}
Stop-Core
$form=New-Object Windows.Forms.Form;$form.Text='CSAssist V1.26 主机控制台';$form.ClientSize=New-Object Drawing.Size(970,910);$form.MinimumSize=New-Object Drawing.Size(986,949);$form.StartPosition='CenterScreen';$form.Font=New-Object Drawing.Font('Microsoft YaHei UI',9);$form.BackColor=[Drawing.Color]::FromArgb(245,247,251)

$g=New-Object Windows.Forms.GroupBox;$g.Text='采集与模型';$g.SetBounds(15,12,940,120);$form.Controls.Add($g)
[void](L $g 'ONNX 模型' 15 31 90);$model=T $g (Join-Path $root 'cs1.6-26s-416-fp16.onnx') 105 27 650
$browse=New-Object Windows.Forms.Button;$browse.Text='浏览...';$browse.SetBounds(770,26,110,28);$g.Controls.Add($browse);$browse.Add_Click({$d=New-Object Windows.Forms.OpenFileDialog;$d.Filter='ONNX (*.onnx)|*.onnx';if($d.ShowDialog() -eq 'OK'){$model.Text=$d.FileName}})
[void](L $g 'ROI' 15 75 35);$roi=S $g @('416','320','256') $cfg.roi 50 70 80
[void](L $g '采集源' 150 75 60);$capture=S $g @('monitor','window') $cfg.capture 210 70 100
[void](L $g 'WGC缓冲' 330 75 70);$buffers=S $g @('2','3','1') $cfg.buffers 400 70 65
[void](L $g '推理后端' 485 75 70);$backend=S $g @('openvino','directml') $cfg.backend 555 70 110
[void](L $g 'Request' 690 75 55);$requests=S $g @('1','2') $cfg.requests 745 70 60
$preview=C $g '显示实时预览窗口' $cfg.preview 15 98 180

$net=New-Object Windows.Forms.GroupBox;$net.Text='控制输出：双机 UDP / MAKCU 主机直连（无 Token）';$net.SetBounds(15,140,940,70);$form.Controls.Add($net)
[void](L $net '副机 IPv4' 15 30 75);$ip=T $net $cfg.receiver_ip 90 26 160
[void](L $net 'UDP端口' 275 30 65);$port=T $net $cfg.port 340 26 80
[void](L $net '输出' 445 30 40);$outputMode=S $net @('udp','makcu') $cfg.output_mode 485 26 85
[void](L $net 'MAKCU COM' 585 30 80);$comItems=@([IO.Ports.SerialPort]::GetPortNames())+@('COM5');$comItems=@($comItems|Select-Object -Unique);$makcuPort=SF $net $comItems $cfg.makcu_port 665 26 85
[void](L $net '波特率' 760 30 55);$makcuBaud=S $net @('auto','4000000','115200') $cfg.makcu_baud 815 26 105

$tg=New-Object Windows.Forms.GroupBox;$tg.Text='目标识别开关与优先级（数字越小越优先）';$tg.SetBounds(15,218,940,82);$form.Controls.Add($tg)
$head=C $tg '启用头部（类别1）' $cfg.enable_head 15 28 180
[void](L $tg '头部优先级' 210 31 85);$headPriority=T $tg $cfg.head_priority 295 27 60
$body=C $tg '启用身体（类别0）' $cfg.enable_body 390 28 180
[void](L $tg '身体优先级' 585 31 85);$bodyPriority=T $tg $cfg.body_priority 670 27 60
[void](L $tg '两项都关闭：不输出' 760 31 160)

$pg=New-Object Windows.Forms.GroupBox;$pg.Text='PID 与移动稳定性';$pg.SetBounds(15,308,940,180);$form.Controls.Add($pg)
[void](L $pg 'X Kp/Ki/Kd' 15 32 90);$kpx=T $pg $cfg.kp_x 105 28 70;$kix=T $pg $cfg.ki_x 180 28 70;$kdx=T $pg $cfg.kd_x 255 28 70
[void](L $pg 'Y Kp/Ki/Kd' 355 32 90);$kpy=T $pg $cfg.kp_y 445 28 70;$kiy=T $pg $cfg.ki_y 520 28 70;$kdy=T $pg $cfg.kd_y 595 28 70
[void](L $pg '死区(px)' 15 76 70);$dead=T $pg $cfg.deadzone 85 72 70
[void](L $pg '最大步长(0不限)' 180 76 115);$maxMove=T $pg $cfg.max_move 295 72 70
[void](L $pg '平滑(0~1)' 390 76 80);$smooth=T $pg $cfg.smooth 470 72 70
[void](L $pg '置信度' 565 76 65);$confidence=T $pg $cfg.confidence 630 72 70
[void](L $pg '头部位置' 725 76 70);$headY=T $pg $cfg.head_y 795 72 55
[void](L $pg '身体位置' 15 116 75);$bodyY=T $pg $cfg.body_y 90 112 55
$assist=C $pg '启用全局热键控制输出' $true 185 112 260
[void](L $pg 'max step=0 不设用户步长上限；协议保留 int16 安全边界。' 465 116 460)
[void](L $pg '触发热键' 15 149 65);$hotkey=SF $pg @('mouse-right','mouse-middle','mouse-x1','mouse-x2','mouse-left','key-f9','key-space','key-leftshift','key-leftctrl','key-alt','key-q','key-e','key-ctrl+f9','key-ctrl+shift+f9','key-alt+f9') $cfg.hotkey 82 144 190
[void](L $pg '触发模式' 290 149 65);$hotkeyMode=S $pg @('hold','toggle') $cfg.hotkey_mode 357 144 100
$crosshair=C $pg '启用准星识别（F8采样）' $cfg.crosshair_enabled 485 145 240

$start=New-Object Windows.Forms.Button;$start.Text='启动主机推理';$start.SetBounds(16,503,155,40);$form.Controls.Add($start)
$stop=New-Object Windows.Forms.Button;$stop.Text='停止推理';$stop.SetBounds(180,503,110,40);$form.Controls.Add($stop)
$test=New-Object Windows.Forms.Button;$test.Text='测试输出设备';$test.SetBounds(300,503,190,40);$form.Controls.Add($test)
$status=L $form '状态：未启动' 510 511 440
$diag=New-Object Windows.Forms.GroupBox;$diag.Text='实时诊断';$diag.SetBounds(15,553,940,90);$form.Controls.Add($diag)
$physical=L $diag '全局输入：-' 15 25 180;$core=L $diag '核心热键状态：-' 205 25 180;$targetState=L $diag '目标：-' 395 25 180;$udpState=L $diag 'UDP：-' 585 25 330
$summary=L $diag '只有热键有效、目标有效且 PID 输出非零时才发送；启用准星后须先按 F8 采样。' 15 55 900
[void](L $form '关键日志（自动读取 logs/perf_*.txt）：' 15 653 600)
$debug=New-Object Windows.Forms.TextBox;$debug.SetBounds(15,678,940,205);$debug.Multiline=$true;$debug.ReadOnly=$true;$debug.ScrollBars='Both';$debug.WordWrap=$false;$debug.Font=New-Object Drawing.Font('Consolas',8);$form.Controls.Add($debug)

$start.Add_Click({
 try{
  if($script:child -and -not$script:child.HasExited){throw '推理已在运行，请先停止。'}
  if(-not(Test-Path $exe)){throw '缺少 WGCMonitorROI.exe。'};if(-not(Test-Path $model.Text)){throw '找不到 ONNX 模型。'}
  $selectedOutput=[string]$outputMode.SelectedItem
  if($selectedOutput -eq 'udp'){$addr=[Net.IPAddress]::None;if(-not[Net.IPAddress]::TryParse($ip.Text,[ref]$addr)-or$addr.AddressFamily-ne[Net.Sockets.AddressFamily]::InterNetwork){throw '副机 IPv4 地址无效。'};$p=[int](N $port 'UDP端口' 1 65535)}
  else{if($makcuPort.Text -notmatch '^COM[1-9][0-9]*$'){throw 'MAKCU COM 端口格式无效，例如 COM5。'}}
  $mx=N $maxMove '最大步长' 0 32767;$dz=N $dead '死区' 0 416;$sm=N $smooth '平滑' 0 1
  $hy=N $headY '头部位置' 0 1;$by=N $bodyY '身体位置' 0 1;$cf=N $confidence '置信度' 0 1
  $hp=[int](N $headPriority '头部优先级' 1 1000);$bp=[int](N $bodyPriority '身体优先级' 1 1000)
  foreach($e in @(@($kpx,'KpX'),@($kix,'KiX'),@($kdx,'KdX'),@($kpy,'KpY'),@($kiy,'KiY'),@($kdy,'KdY'))){[void](N $e[0] $e[1] -1000 1000)}
  $argsList=@('--capture',[string]$capture.SelectedItem,'--roi',[string]$roi.SelectedItem,'--model',('"' + $model.Text.Replace('"','\"') + '"'),'--backend',[string]$backend.SelectedItem,'--ov-requests',[string]$requests.SelectedItem,'--dispatch','event','--wgc-buffers',[string]$buffers.SelectedItem,'--output-mode',$selectedOutput)
  if($selectedOutput -eq 'udp'){$argsList+=@('--udp-ip',$ip.Text,'--udp-port',[string]$p)}else{$argsList+=@('--makcu-port',$makcuPort.Text,'--makcu-baud',[string]$makcuBaud.SelectedItem)}
  if($assist.Checked){$argsList+=@('--assist-arm','--assist-hotkey',[string]$hotkey.Text,'--assist-hotkey-mode',[string]$hotkeyMode.SelectedItem,'--pid-kp-x',$kpx.Text,'--pid-ki-x',$kix.Text,'--pid-kd-x',$kdx.Text,'--pid-kp-y',$kpy.Text,'--pid-ki-y',$kiy.Text,'--pid-kd-y',$kdy.Text,'--pid-deadzone',[string]$dz,'--pid-max',[string]$mx,'--pid-smooth',[string]$sm,'--aim-head-y',[string]$hy,'--aim-body-y',[string]$by,'--aim-conf',[string]$cf,'--aim-head-enabled',[string][int]$head.Checked,'--aim-body-enabled',[string][int]$body.Checked,'--aim-head-priority',[string]$hp,'--aim-body-priority',[string]$bp)}
  if($crosshair.Checked){$argsList+='--crosshair-enable'}
  if(-not$preview.Checked){$argsList+='--no-preview'}
  $psi=New-Object Diagnostics.ProcessStartInfo;$psi.FileName=$exe;$psi.WorkingDirectory=$root;$psi.Arguments=($argsList -join ' ');$psi.UseShellExecute=$true;$psi.CreateNoWindow=$false;$psi.WindowStyle='Normal'
  Save-Cfg;$script:started=Get-Date;$script:child=[Diagnostics.Process]::Start($psi);$status.Text='运行中：'+$backend.SelectedItem+' / EVENT / '+$requests.SelectedItem+' request';$debug.Text='WGCMonitorROI.exe '+$psi.Arguments
 }catch{[Windows.Forms.MessageBox]::Show($_.Exception.Message,'启动失败','OK','Error')|Out-Null}
})
$stop.Add_Click({Stop-Core;$status.Text='状态：已停止'})
$test.Add_Click({try{if([string]$outputMode.SelectedItem -eq 'makcu'){if($makcuPort.Text -notmatch '^COM[1-9][0-9]*
function V([string]$line,[string]$key){$m=[regex]::Match($line,'(?:^|\s)'+[regex]::Escape($key)+'=([^\s|]+)');if($m.Success){return $m.Groups[1].Value};return '-'}
$timer=New-Object Windows.Forms.Timer;$timer.Interval=350
$timer.Add_Tick({
 try{
  $physical.Text='热键配置：'+[string]$hotkey.Text
  if($script:child -and $script:child.HasExited){$status.Text='推理进程已退出，代码 '+$script:child.ExitCode;$script:child=$null}
  if($script:started -eq [datetime]::MinValue){return}
  $dir=Join-Path $root 'logs';if(-not(Test-Path $dir)){return}
  $log=Get-ChildItem $dir -Filter 'perf_*.txt' -File -ErrorAction SilentlyContinue|Where-Object{$_.CreationTime -ge $script:started.AddSeconds(-2)}|Sort-Object LastWriteTime -Descending|Select-Object -First 1
  if(-not$log){return};$recent=@(Get-Content $log.FullName -Tail 80);$line=$recent|Where-Object{$_ -match '^\[PERF\]'}|Select-Object -Last 1
  if($line){$rmb=V $line 'RMBHeld';$found=V $line 'TargetFound';$sent=V $line 'UDPPacketsSent';$noTarget=V $line 'UDPNoTargetSuppressed';$noMove=V $line 'UDPNoMoveSuppressed';$stale=V $line 'UDPStaleTargetSuppressed';$core.Text='核心热键状态：'+$rmb;$targetState.Text='目标：'+$(if($found -eq '1'){'有效'}else{'无'});$udpState.Text='发送 '+$sent+' | 无目标抑制 '+$noTarget+' | 零移动 '+$noMove+' | 过期 '+$stale
   if($rmb -eq '1' -and $found -eq '1'){$summary.Text='热键和目标已满足；仅 PID 产生非零整数移动量才会发送。'}else{$summary.Text='等待热键、目标或有效准星；条件不满足时不发送 UDP。'}
   $status.Text='运行中 | WGC '+(V $line 'WGCFrame/s')+'/s | 推理 '+(V $line 'Inference/s')+'/s | UDP错误 '+(V $line 'UDPSendErrors')}
  $debug.Text='日志：'+$log.Name+[Environment]::NewLine+(($recent|Where-Object{$_ -match '^\[(INPUT|CONTROL|PERF|ERROR)\]'}|Select-Object -Last 12)-join ([Environment]::NewLine+[Environment]::NewLine))
 }catch{}
})
$timer.Start()
$form.Add_FormClosing({$timer.Stop();Stop-Core;try{Save-Cfg}catch{}})
[void]$form.ShowDialog()){throw 'MAKCU COM 端口格式无效，例如 COM5。'}}$mx=N $maxMove '最大步长' 0 32767;$dz=N $dead '死区' 0 416;$sm=N $smooth '平滑' 0 1
  $hy=N $headY '头部位置' 0 1;$by=N $bodyY '身体位置' 0 1;$cf=N $confidence '置信度' 0 1
  $hp=[int](N $headPriority '头部优先级' 1 1000);$bp=[int](N $bodyPriority '身体优先级' 1 1000)
  foreach($e in @(@($kpx,'KpX'),@($kix,'KiX'),@($kdx,'KdX'),@($kpy,'KpY'),@($kiy,'KiY'),@($kdy,'KdY'))){[void](N $e[0] $e[1] -1000 1000)}
  $argsList=@('--capture',[string]$capture.SelectedItem,'--roi',[string]$roi.SelectedItem,'--model',('"' + $model.Text.Replace('"','\"') + '"'),'--backend',[string]$backend.SelectedItem,'--ov-requests',[string]$requests.SelectedItem,'--dispatch','event','--wgc-buffers',[string]$buffers.SelectedItem,'--udp-ip',$ip.Text,'--udp-port',[string]$p)
  if($assist.Checked){$argsList+=@('--assist-arm','--assist-hotkey',[string]$hotkey.Text,'--assist-hotkey-mode',[string]$hotkeyMode.SelectedItem,'--pid-kp-x',$kpx.Text,'--pid-ki-x',$kix.Text,'--pid-kd-x',$kdx.Text,'--pid-kp-y',$kpy.Text,'--pid-ki-y',$kiy.Text,'--pid-kd-y',$kdy.Text,'--pid-deadzone',[string]$dz,'--pid-max',[string]$mx,'--pid-smooth',[string]$sm,'--aim-head-y',[string]$hy,'--aim-body-y',[string]$by,'--aim-conf',[string]$cf,'--aim-head-enabled',[string][int]$head.Checked,'--aim-body-enabled',[string][int]$body.Checked,'--aim-head-priority',[string]$hp,'--aim-body-priority',[string]$bp)}
  if($crosshair.Checked){$argsList+='--crosshair-enable'}
  if(-not$preview.Checked){$argsList+='--no-preview'}
  $psi=New-Object Diagnostics.ProcessStartInfo;$psi.FileName=$exe;$psi.WorkingDirectory=$root;$psi.Arguments=($argsList -join ' ');$psi.UseShellExecute=$true;$psi.CreateNoWindow=$false;$psi.WindowStyle='Normal'
  Save-Cfg;$script:started=Get-Date;$script:child=[Diagnostics.Process]::Start($psi);$status.Text='运行中：'+$backend.SelectedItem+' / EVENT / '+$requests.SelectedItem+' request';$debug.Text='WGCMonitorROI.exe '+$psi.Arguments
 }catch{[Windows.Forms.MessageBox]::Show($_.Exception.Message,'启动失败','OK','Error')|Out-Null}
})
$stop.Add_Click({Stop-Core;$status.Text='状态：已停止'})
$test.Add_Click({try{$p=[int](N $port 'UDP端口' 1 65535);$u=New-Object Net.Sockets.UdpClient;$packet='CSCTRL2|0|0|0|'+([DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds());$b=[Text.Encoding]::ASCII.GetBytes($packet);[void]$u.Send($b,$b.Length,$ip.Text,$p);$u.Close();[Windows.Forms.MessageBox]::Show('手动诊断包已发送，不会移动鼠标。','UDP测试')|Out-Null}catch{[Windows.Forms.MessageBox]::Show($_.Exception.Message,'UDP测试失败')|Out-Null}})
function V([string]$line,[string]$key){$m=[regex]::Match($line,'(?:^|\s)'+[regex]::Escape($key)+'=([^\s|]+)');if($m.Success){return $m.Groups[1].Value};return '-'}
$timer=New-Object Windows.Forms.Timer;$timer.Interval=350
$timer.Add_Tick({
 try{
  $physical.Text='热键配置：'+[string]$hotkey.Text
  if($script:child -and $script:child.HasExited){$status.Text='推理进程已退出，代码 '+$script:child.ExitCode;$script:child=$null}
  if($script:started -eq [datetime]::MinValue){return}
  $dir=Join-Path $root 'logs';if(-not(Test-Path $dir)){return}
  $log=Get-ChildItem $dir -Filter 'perf_*.txt' -File -ErrorAction SilentlyContinue|Where-Object{$_.CreationTime -ge $script:started.AddSeconds(-2)}|Sort-Object LastWriteTime -Descending|Select-Object -First 1
  if(-not$log){return};$recent=@(Get-Content $log.FullName -Tail 80);$line=$recent|Where-Object{$_ -match '^\[PERF\]'}|Select-Object -Last 1
  if($line){$rmb=V $line 'RMBHeld';$found=V $line 'TargetFound';$sent=V $line 'UDPPacketsSent';$noTarget=V $line 'UDPNoTargetSuppressed';$noMove=V $line 'UDPNoMoveSuppressed';$stale=V $line 'UDPStaleTargetSuppressed';$core.Text='核心热键状态：'+$rmb;$targetState.Text='目标：'+$(if($found -eq '1'){'有效'}else{'无'});$udpState.Text='发送 '+$sent+' | 无目标抑制 '+$noTarget+' | 零移动 '+$noMove+' | 过期 '+$stale
   if($rmb -eq '1' -and $found -eq '1'){$summary.Text='热键和目标已满足；仅 PID 产生非零整数移动量才会发送。'}else{$summary.Text='等待热键、目标或有效准星；条件不满足时不发送 UDP。'}
   $status.Text='运行中 | WGC '+(V $line 'WGCFrame/s')+'/s | 推理 '+(V $line 'Inference/s')+'/s | UDP错误 '+(V $line 'UDPSendErrors')}
  $debug.Text='日志：'+$log.Name+[Environment]::NewLine+(($recent|Where-Object{$_ -match '^\[(INPUT|CONTROL|PERF|ERROR)\]'}|Select-Object -Last 12)-join ([Environment]::NewLine+[Environment]::NewLine))
 }catch{}
})
$timer.Start()
$form.Add_FormClosing({$timer.Stop();Stop-Core;try{Save-Cfg}catch{}})
[void]$form.ShowDialog()){throw 'MAKCU COM 端口格式无效，例如 COM5。'};$testArgs=@('--makcu-test','--makcu-port',$makcuPort.Text,'--makcu-baud',[string]$makcuBaud.SelectedItem);Start-Process -FilePath $exe -ArgumentList $testArgs -WorkingDirectory $root -Wait|Out-Null;[Windows.Forms.MessageBox]::Show('连接测试进程已结束。请检查命令行中的 [MAKCU TEST] 或错误信息。','MAKCU 测试')|Out-Null}else{$p=[int](N $port 'UDP端口' 1 65535);$u=New-Object Net.Sockets.UdpClient;$packet='CSCTRL2|0|0|0|'+([DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds());$b=[Text.Encoding]::ASCII.GetBytes($packet);[void]$u.Send($b,$b.Length,$ip.Text,$p);$u.Close();[Windows.Forms.MessageBox]::Show('手动诊断包已发送，不会移动鼠标。','UDP测试')|Out-Null}}catch{[Windows.Forms.MessageBox]::Show($_.Exception.Message,'输出设备测试失败')|Out-Null}})
function V([string]$line,[string]$key){$m=[regex]::Match($line,'(?:^|\s)'+[regex]::Escape($key)+'=([^\s|]+)');if($m.Success){return $m.Groups[1].Value};return '-'}
$timer=New-Object Windows.Forms.Timer;$timer.Interval=350
$timer.Add_Tick({
 try{
  $physical.Text='热键配置：'+[string]$hotkey.Text
  if($script:child -and $script:child.HasExited){$status.Text='推理进程已退出，代码 '+$script:child.ExitCode;$script:child=$null}
  if($script:started -eq [datetime]::MinValue){return}
  $dir=Join-Path $root 'logs';if(-not(Test-Path $dir)){return}
  $log=Get-ChildItem $dir -Filter 'perf_*.txt' -File -ErrorAction SilentlyContinue|Where-Object{$_.CreationTime -ge $script:started.AddSeconds(-2)}|Sort-Object LastWriteTime -Descending|Select-Object -First 1
  if(-not$log){return};$recent=@(Get-Content $log.FullName -Tail 80);$line=$recent|Where-Object{$_ -match '^\[PERF\]'}|Select-Object -Last 1
  if($line){$rmb=V $line 'RMBHeld';$found=V $line 'TargetFound';$sent=V $line 'UDPPacketsSent';$noTarget=V $line 'UDPNoTargetSuppressed';$noMove=V $line 'UDPNoMoveSuppressed';$stale=V $line 'UDPStaleTargetSuppressed';$core.Text='核心热键状态：'+$rmb;$targetState.Text='目标：'+$(if($found -eq '1'){'有效'}else{'无'});$udpState.Text='发送 '+$sent+' | 无目标抑制 '+$noTarget+' | 零移动 '+$noMove+' | 过期 '+$stale
   if($rmb -eq '1' -and $found -eq '1'){$summary.Text='热键和目标已满足；仅 PID 产生非零整数移动量才会发送。'}else{$summary.Text='等待热键、目标或有效准星；条件不满足时不发送 UDP。'}
   $status.Text='运行中 | WGC '+(V $line 'WGCFrame/s')+'/s | 推理 '+(V $line 'Inference/s')+'/s | UDP错误 '+(V $line 'UDPSendErrors')}
  $debug.Text='日志：'+$log.Name+[Environment]::NewLine+(($recent|Where-Object{$_ -match '^\[(INPUT|CONTROL|PERF|ERROR)\]'}|Select-Object -Last 12)-join ([Environment]::NewLine+[Environment]::NewLine))
 }catch{}
})
$timer.Start()
$form.Add_FormClosing({$timer.Stop();Stop-Core;try{Save-Cfg}catch{}})
[void]$form.ShowDialog()){throw 'MAKCU COM 端口格式无效，例如 COM5。'}}$mx=N $maxMove '最大步长' 0 32767;$dz=N $dead '死区' 0 416;$sm=N $smooth '平滑' 0 1
  $hy=N $headY '头部位置' 0 1;$by=N $bodyY '身体位置' 0 1;$cf=N $confidence '置信度' 0 1
  $hp=[int](N $headPriority '头部优先级' 1 1000);$bp=[int](N $bodyPriority '身体优先级' 1 1000)
  foreach($e in @(@($kpx,'KpX'),@($kix,'KiX'),@($kdx,'KdX'),@($kpy,'KpY'),@($kiy,'KiY'),@($kdy,'KdY'))){[void](N $e[0] $e[1] -1000 1000)}
  $argsList=@('--capture',[string]$capture.SelectedItem,'--roi',[string]$roi.SelectedItem,'--model',('"' + $model.Text.Replace('"','\"') + '"'),'--backend',[string]$backend.SelectedItem,'--ov-requests',[string]$requests.SelectedItem,'--dispatch','event','--wgc-buffers',[string]$buffers.SelectedItem,'--udp-ip',$ip.Text,'--udp-port',[string]$p)
  if($assist.Checked){$argsList+=@('--assist-arm','--assist-hotkey',[string]$hotkey.Text,'--assist-hotkey-mode',[string]$hotkeyMode.SelectedItem,'--pid-kp-x',$kpx.Text,'--pid-ki-x',$kix.Text,'--pid-kd-x',$kdx.Text,'--pid-kp-y',$kpy.Text,'--pid-ki-y',$kiy.Text,'--pid-kd-y',$kdy.Text,'--pid-deadzone',[string]$dz,'--pid-max',[string]$mx,'--pid-smooth',[string]$sm,'--aim-head-y',[string]$hy,'--aim-body-y',[string]$by,'--aim-conf',[string]$cf,'--aim-head-enabled',[string][int]$head.Checked,'--aim-body-enabled',[string][int]$body.Checked,'--aim-head-priority',[string]$hp,'--aim-body-priority',[string]$bp)}
  if($crosshair.Checked){$argsList+='--crosshair-enable'}
  if(-not$preview.Checked){$argsList+='--no-preview'}
  $psi=New-Object Diagnostics.ProcessStartInfo;$psi.FileName=$exe;$psi.WorkingDirectory=$root;$psi.Arguments=($argsList -join ' ');$psi.UseShellExecute=$true;$psi.CreateNoWindow=$false;$psi.WindowStyle='Normal'
  Save-Cfg;$script:started=Get-Date;$script:child=[Diagnostics.Process]::Start($psi);$status.Text='运行中：'+$backend.SelectedItem+' / EVENT / '+$requests.SelectedItem+' request';$debug.Text='WGCMonitorROI.exe '+$psi.Arguments
 }catch{[Windows.Forms.MessageBox]::Show($_.Exception.Message,'启动失败','OK','Error')|Out-Null}
})
$stop.Add_Click({Stop-Core;$status.Text='状态：已停止'})
$test.Add_Click({try{$p=[int](N $port 'UDP端口' 1 65535);$u=New-Object Net.Sockets.UdpClient;$packet='CSCTRL2|0|0|0|'+([DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds());$b=[Text.Encoding]::ASCII.GetBytes($packet);[void]$u.Send($b,$b.Length,$ip.Text,$p);$u.Close();[Windows.Forms.MessageBox]::Show('手动诊断包已发送，不会移动鼠标。','UDP测试')|Out-Null}catch{[Windows.Forms.MessageBox]::Show($_.Exception.Message,'UDP测试失败')|Out-Null}})
function V([string]$line,[string]$key){$m=[regex]::Match($line,'(?:^|\s)'+[regex]::Escape($key)+'=([^\s|]+)');if($m.Success){return $m.Groups[1].Value};return '-'}
$timer=New-Object Windows.Forms.Timer;$timer.Interval=350
$timer.Add_Tick({
 try{
  $physical.Text='热键配置：'+[string]$hotkey.Text
  if($script:child -and $script:child.HasExited){$status.Text='推理进程已退出，代码 '+$script:child.ExitCode;$script:child=$null}
  if($script:started -eq [datetime]::MinValue){return}
  $dir=Join-Path $root 'logs';if(-not(Test-Path $dir)){return}
  $log=Get-ChildItem $dir -Filter 'perf_*.txt' -File -ErrorAction SilentlyContinue|Where-Object{$_.CreationTime -ge $script:started.AddSeconds(-2)}|Sort-Object LastWriteTime -Descending|Select-Object -First 1
  if(-not$log){return};$recent=@(Get-Content $log.FullName -Tail 80);$line=$recent|Where-Object{$_ -match '^\[PERF\]'}|Select-Object -Last 1
  if($line){$rmb=V $line 'RMBHeld';$found=V $line 'TargetFound';$sent=V $line 'UDPPacketsSent';$noTarget=V $line 'UDPNoTargetSuppressed';$noMove=V $line 'UDPNoMoveSuppressed';$stale=V $line 'UDPStaleTargetSuppressed';$core.Text='核心热键状态：'+$rmb;$targetState.Text='目标：'+$(if($found -eq '1'){'有效'}else{'无'});$udpState.Text='发送 '+$sent+' | 无目标抑制 '+$noTarget+' | 零移动 '+$noMove+' | 过期 '+$stale
   if($rmb -eq '1' -and $found -eq '1'){$summary.Text='热键和目标已满足；仅 PID 产生非零整数移动量才会发送。'}else{$summary.Text='等待热键、目标或有效准星；条件不满足时不发送 UDP。'}
   $status.Text='运行中 | WGC '+(V $line 'WGCFrame/s')+'/s | 推理 '+(V $line 'Inference/s')+'/s | UDP错误 '+(V $line 'UDPSendErrors')}
  $debug.Text='日志：'+$log.Name+[Environment]::NewLine+(($recent|Where-Object{$_ -match '^\[(INPUT|CONTROL|PERF|ERROR)\]'}|Select-Object -Last 12)-join ([Environment]::NewLine+[Environment]::NewLine))
 }catch{}
})
$timer.Start()
$form.Add_FormClosing({$timer.Stop();Stop-Core;try{Save-Cfg}catch{}})
[void]$form.ShowDialog()