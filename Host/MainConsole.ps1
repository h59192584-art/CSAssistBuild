#requires -Version 5.1
# CSAssist V1.46.1 Host GUI. WGC → OpenCL → OpenVINO RemoteTensor; V1.43.1 motion/PID retained.
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing
[Windows.Forms.Application]::EnableVisualStyles()
$root=Split-Path -Parent $MyInvocation.MyCommand.Path
$exe=Join-Path $root 'WGCMonitorROI.exe'
$cfgPath=Join-Path $root 'dual_config.json'
$runtimePath=Join-Path $root 'runtime_params.ini'
$defaults=[ordered]@{
 receiver_ip='192.168.77.2';port=46792;roi=416;model_size=416;capture='monitor';buffers=2;backend='openvino';requests=1;gpu_input=$true;ov_remote=$true;ov_async=$true;ov_input='fp32';gpu_input_version=1;preview=$false;idle_inference_fps=180;active_inference_fps=180;ov_queue_priority='medium';ov_queue_throttle='medium'
 model=(Join-Path $root 'cs1.6-26s-416-fp16.onnx')
 hotkey='mouse-right';hotkey_mode='hold';crosshair_enabled=$false;crosshair_mode='sampled-hsv';crosshair_search_radius=36;crosshair_min_pixels=3;crosshair_h_min=0;crosshair_h_max=179;crosshair_s_min=100;crosshair_s_max=255;crosshair_v_min=100;crosshair_v_max=255;crosshair_rgb_r=0;crosshair_rgb_g=255;crosshair_rgb_b=0;crosshair_rgb_tolerance=45;output_mode='udp';makcu_port='COM5';makcu_baud='auto'
 kp_x='0.12';ki_x='0';kd_x='0';kp_y='0.12';ki_y='0';kd_y='0';deadzone='1.5';max_move='0';smooth='0.45';confidence='0.35';derivative_filter_ms='8'
 prediction_enabled=$true;latency_comp_ms='8';max_prediction_ms='35';max_lead_px='12';velocity_alpha='0.35';max_target_speed='2500'
 class0_enabled=$true;class0_priority='2';class0_x='0.5';class0_y='0.3';class0_confidence='0.35'
 class1_enabled=$true;class1_priority='1';class1_x='0.5';class1_y='0.5';class1_confidence='0.35'
 class2_enabled=$false;class2_priority='100';class2_x='0.5';class2_y='0.5';class2_confidence='0.35'
 class3_enabled=$false;class3_priority='100';class3_x='0.5';class3_y='0.5';class3_confidence='0.35'
 class4_enabled=$false;class4_priority='100';class4_x='0.5';class4_y='0.5';class4_confidence='0.35'
 class5_enabled=$false;class5_priority='100';class5_x='0.5';class5_y='0.5';class5_confidence='0.35'
 class6_enabled=$false;class6_priority='100';class6_x='0.5';class6_y='0.5';class6_confidence='0.35'
}
try{$cfg=Get-Content $cfgPath -Raw -Encoding UTF8|ConvertFrom-Json}catch{$cfg=[pscustomobject]$defaults}
$hasGpuInputVersion=($null -ne $cfg.gpu_input_version)
foreach($k in $defaults.Keys){if($null -eq $cfg.$k){$cfg|Add-Member -NotePropertyName $k -NotePropertyValue $defaults[$k] -Force}}
if(-not $hasGpuInputVersion){$cfg.gpu_input=$true;$cfg.ov_remote=$true;$cfg.ov_async=$true;$cfg.ov_input='fp32';$cfg.gpu_input_version=1;$cfg.preview=$false}
if([string]$cfg.idle_inference_fps -eq '15' -and [string]$cfg.active_inference_fps -eq '60'){$cfg.idle_inference_fps=180;$cfg.active_inference_fps=180}
if([string]$cfg.ov_queue_priority -eq 'low' -and [string]$cfg.ov_queue_throttle -eq 'high'){$cfg.ov_queue_priority='medium';$cfg.ov_queue_throttle='medium'}
$script:child=$null;$script:started=[datetime]::MinValue
function L($p,$t,$x,$y,$w=100){$a=New-Object Windows.Forms.Label;$a.Text=$t;$a.SetBounds($x,$y,$w,24);$p.Controls.Add($a);return $a}
function T($p,$v,$x,$y,$w=70){$a=New-Object Windows.Forms.TextBox;$a.Text=[string]$v;$a.SetBounds($x,$y,$w,26);$p.Controls.Add($a);return $a}
function C($p,$t,$v,$x,$y,$w=180){$a=New-Object Windows.Forms.CheckBox;$a.Text=$t;$a.Checked=[bool]$v;$a.SetBounds($x,$y,$w,25);$p.Controls.Add($a);return $a}
function S($p,$items,$v,$x,$y,$w=100){$a=New-Object Windows.Forms.ComboBox;$a.SetBounds($x,$y,$w,26);$a.DropDownStyle='DropDownList';[void]$a.Items.AddRange($items);$i=$a.Items.IndexOf([string]$v);if($i -lt 0){$i=0};$a.SelectedIndex=$i;$p.Controls.Add($a);return $a}
function SF($p,$items,$v,$x,$y,$w=150){$a=New-Object Windows.Forms.ComboBox;$a.SetBounds($x,$y,$w,26);$a.DropDownStyle='DropDown';[void]$a.Items.AddRange($items);$a.Text=[string]$v;$p.Controls.Add($a);return $a}
function Num($value,$name,$min,$max){
 $v=0.0;$ok=[double]::TryParse([string]$value,[Globalization.NumberStyles]::Float,[Globalization.CultureInfo]::InvariantCulture,[ref]$v)
 if((-not $ok)-or[double]::IsNaN($v)-or[double]::IsInfinity($v)-or$v-lt$min-or$v-gt$max){throw ('{0} 必须是 {1} 到 {2} 之间的有限数字' -f $name,$min,$max)}
 return $v
}
function Stop-Core {
 $taskkill=Join-Path $env:SystemRoot 'System32\taskkill.exe'
 if($script:child){try{if(-not$script:child.HasExited){if(Test-Path -LiteralPath $taskkill){& $taskkill /PID ([string]$script:child.Id) /T /F 2>$null|Out-Null};[void]$script:child.WaitForExit(1500)}}catch{}}
 $script:child=$null
 try{$full=[IO.Path]::GetFullPath($exe);Get-CimInstance Win32_Process -Filter "Name='WGCMonitorROI.exe'" -ErrorAction SilentlyContinue|ForEach-Object{try{if($_.ExecutablePath-and([IO.Path]::GetFullPath($_.ExecutablePath)-ieq$full)){if(Test-Path -LiteralPath $taskkill){& $taskkill /PID ([string]$_.ProcessId) /T /F 2>$null|Out-Null}}}catch{}}}catch{}
}

Stop-Core
$form=New-Object Windows.Forms.Form
$form.Text='CSAssist V1.46.1 主机控制台（GPU原生输入）'
$form.ClientSize=New-Object Drawing.Size(1040,1200);$form.MinimumSize=New-Object Drawing.Size(1056,1239)
$form.StartPosition='CenterScreen';$form.Font=New-Object Drawing.Font('Microsoft YaHei UI',9)
$form.BackColor=[Drawing.Color]::FromArgb(245,247,251);$form.AutoScroll=$true

$g=New-Object Windows.Forms.GroupBox;$g.Text='采集与模型（模型尺寸/模型文件/后端需重启；ROI 可实时修改）';$g.SetBounds(15,12,1010,125);$form.Controls.Add($g)
[void](L $g 'ONNX 模型' 15 31 90);$model=T $g $cfg.model 105 27 760
$browse=New-Object Windows.Forms.Button;$browse.Text='浏览...';$browse.SetBounds(875,26,110,28);$g.Controls.Add($browse)
$browse.Add_Click({$d=New-Object Windows.Forms.OpenFileDialog;$d.Filter='ONNX 模型 (*.onnx)|*.onnx';$d.CheckFileExists=$true;if($d.ShowDialog() -eq 'OK'){$model.Text=$d.FileName}})
[void](L $g '采集 ROI' 15 75 60);$roi=S $g @('256','320','416','512','640','768') $cfg.roi 75 70 70
[void](L $g '模型尺寸' 160 75 65);$modelSize=S $g @('256','320','416') $cfg.model_size 225 70 70
[void](L $g '采集源' 315 75 55);$capture=S $g @('monitor','window') $cfg.capture 370 70 85
[void](L $g 'WGC缓冲' 470 75 60);$buffers=S $g @('1','2','3') $cfg.buffers 530 70 55
[void](L $g '后端' 600 75 40);$backend=S $g @('openvino','directml') $cfg.backend 640 70 95
[void](L $g 'Request' 750 75 55);$requests=S $g @('1','2') $cfg.requests 805 70 50
$gpuInput=C $g 'GPU 原生输入' $cfg.gpu_input 860 70 90
$preview=C $g '预览' $cfg.preview 950 70 55
$gpuInput.Add_CheckedChanged({if($gpuInput.Checked){$preview.Checked=$false;$preview.Enabled=$false}else{$preview.Enabled=$true}})
if($gpuInput.Checked){$preview.Checked=$false;$preview.Enabled=$false}
[void](L $g '默认 WGC → OpenCL → OpenVINO RemoteTensor；要求 Intel Arc B580 / FP32 / 1 Request / EVENT；GPU 模式关闭旧版预览。' 15 101 970)

$net=New-Object Windows.Forms.GroupBox;$net.Text='控制输出：双机 UDP / MAKCU 主机直连';$net.SetBounds(15,145,1010,70);$form.Controls.Add($net)
[void](L $net '副机 IPv4' 15 30 75);$ip=T $net $cfg.receiver_ip 90 26 160
[void](L $net 'UDP端口' 275 30 65);$port=T $net $cfg.port 340 26 80
[void](L $net '输出' 445 30 40);$outputMode=S $net @('udp','makcu') $cfg.output_mode 485 26 85
[void](L $net 'MAKCU COM' 585 30 80);$comItems=@([IO.Ports.SerialPort]::GetPortNames())+@('COM5');$comItems=@($comItems|Select-Object -Unique);$makcuPort=SF $net $comItems $cfg.makcu_port 665 26 85
[void](L $net '波特率' 760 30 55);$makcuBaud=S $net @('auto','4000000','115200') $cfg.makcu_baud 815 26 105

$cg=New-Object Windows.Forms.GroupBox;$cg.Text='全部识别类别（勾选启用；优先级数字越小越优先；X/Y 为框内相对位置 0~1）';$cg.SetBounds(15,223,1010,230);$form.Controls.Add($cg)
$classNames=@('BODY (0)','HEAD (1)','TEAMMATE (2)','AI (3)','TOOL (4)','DOWN (5)','FYB (6)')
$classGrid=New-Object Windows.Forms.DataGridView;$classGrid.SetBounds(15,25,980,190);$classGrid.AllowUserToAddRows=$false;$classGrid.AllowUserToDeleteRows=$false;$classGrid.RowHeadersVisible=$false;$classGrid.AutoSizeColumnsMode='Fill';$classGrid.SelectionMode='CellSelect';$classGrid.MultiSelect=$false;$classGrid.BackgroundColor=[Drawing.Color]::White;$classGrid.BorderStyle='FixedSingle';$classGrid.RowTemplate.Height=22
$col=New-Object Windows.Forms.DataGridViewTextBoxColumn;$col.Name='Class';$col.HeaderText='识别类别';$col.ReadOnly=$true;[void]$classGrid.Columns.Add($col)
$col=New-Object Windows.Forms.DataGridViewCheckBoxColumn;$col.Name='Enabled';$col.HeaderText='启用';[void]$classGrid.Columns.Add($col)
foreach($spec in @(@('Priority','优先级'),@('X','X位置'),@('Y','Y位置'),@('Confidence','置信度'))){$col=New-Object Windows.Forms.DataGridViewTextBoxColumn;$col.Name=$spec[0];$col.HeaderText=$spec[1];[void]$classGrid.Columns.Add($col)}
for($i=0;$i-lt7;$i++){
 $en=[bool]$cfg.PSObject.Properties["class${i}_enabled"].Value
 $pr=[string]$cfg.PSObject.Properties["class${i}_priority"].Value
 $cx=[string]$cfg.PSObject.Properties["class${i}_x"].Value
 $cy=[string]$cfg.PSObject.Properties["class${i}_y"].Value
 $cf=[string]$cfg.PSObject.Properties["class${i}_confidence"].Value
 $vals=@($classNames[$i],$en,$pr,$cx,$cy,$cf)
 [void]$classGrid.Rows.Add($classNames[$i],$en,$pr,$cx,$cy,$cf)
}
$classGrid.add_CurrentCellDirtyStateChanged({if($classGrid.IsCurrentCellDirty){[void]$classGrid.CommitEdit([Windows.Forms.DataGridViewDataErrorContexts]::Commit)}})
$classGrid.add_DataError({$_.ThrowException=$false})
$cg.Controls.Add($classGrid)

$pg=New-Object Windows.Forms.GroupBox;$pg.Text='PID、延迟补偿与触发设置（PID/类别/ROI/准星可实时应用）';$pg.SetBounds(15,461,1010,190);$form.Controls.Add($pg)
[void](L $pg 'X Kp/Ki/Kd' 15 32 90);$kpx=T $pg $cfg.kp_x 105 28 65;$kix=T $pg $cfg.ki_x 175 28 65;$kdx=T $pg $cfg.kd_x 245 28 65
[void](L $pg 'Y Kp/Ki/Kd' 330 32 90);$kpy=T $pg $cfg.kp_y 420 28 65;$kiy=T $pg $cfg.ki_y 490 28 65;$kdy=T $pg $cfg.kd_y 560 28 65
[void](L $pg '死区(px)' 650 32 60);$dead=T $pg $cfg.deadzone 710 28 60
[void](L $pg '最大步长(0不限)' 790 32 110);$maxMove=T $pg $cfg.max_move 900 28 65
[void](L $pg '平滑' 15 72 40);$smooth=T $pg $cfg.smooth 55 68 60
[void](L $pg '全局置信度' 135 72 80);$confidence=T $pg $cfg.confidence 215 68 60
[void](L $pg '微分滤波(ms)' 295 72 95);$derivative=T $pg $cfg.derivative_filter_ms 390 68 60
$prediction=C $pg '启用速度预测补偿' $cfg.prediction_enabled 475 68 175
[void](L $pg '未测下游延迟(ms)' 660 72 85);$latency=T $pg $cfg.latency_comp_ms 745 68 55
[void](L $pg '最大预测(ms)' 815 72 85);$maxPrediction=T $pg $cfg.max_prediction_ms 900 68 55
[void](L $pg '最大提前(px)' 15 112 85);$maxLead=T $pg $cfg.max_lead_px 100 108 55
[void](L $pg '速度平滑' 175 112 65);$velocityAlpha=T $pg $cfg.velocity_alpha 240 108 55
[void](L $pg '最大目标速度' 315 112 90);$maxSpeed=T $pg $cfg.max_target_speed 405 108 70
$assist=C $pg '启用全局热键输出' $true 500 108 165
[void](L $pg '热键' 680 112 40);$hotkey=SF $pg @('mouse-right','mouse-middle','mouse-x1','mouse-x2','mouse-left','key-f9','key-space','key-leftshift','key-leftctrl','key-alt','key-q','key-e','key-ctrl+f9','key-ctrl+shift+f9','key-alt+f9') $cfg.hotkey 720 108 150
[void](L $pg '模式' 880 112 40);$hotkeyMode=S $pg @('hold','toggle') $cfg.hotkey_mode 920 108 70
[void](L $pg '闲置FPS' 15 150 60);$idleFps=T $pg $cfg.idle_inference_fps 75 146 45
[void](L $pg '触发FPS' 140 150 65);$activeFps=T $pg $cfg.active_inference_fps 205 146 45
[void](L $pg 'GPU队列优先级' 275 150 100);$queuePriority=S $pg @('low','medium','high') $cfg.ov_queue_priority 375 146 85
[void](L $pg 'GPU节流提示' 475 150 85);$queueThrottle=S $pg @('low','medium','high') $cfg.ov_queue_throttle 560 146 85
[void](L $pg '低优先级+高节流更偏向游戏；队列设置重启生效，FPS限制实时生效。' 660 150 340)

function Save-Cfg {
 $classGrid.EndEdit()
 [void](Num $kpx.Text 'KpX' -1000 1000);[void](Num $kix.Text 'KiX' -1000 1000);[void](Num $kdx.Text 'KdX' -1000 1000)
 [void](Num $kpy.Text 'KpY' -1000 1000);[void](Num $kiy.Text 'KiY' -1000 1000);[void](Num $kdy.Text 'KdY' -1000 1000)
 [void](Num $dead.Text '死区' 0 416);[void](Num $maxMove.Text '最大步长' 0 32767);[void](Num $smooth.Text '平滑' 0 1)
 [void](Num $confidence.Text '全局置信度' 0 1);[void](Num $derivative.Text '微分滤波' 1 100)
 [void](Num $latency.Text '未测下游延迟' 0 80);[void](Num $maxPrediction.Text '最大预测' 0 80);[void](Num $maxLead.Text '最大提前' 0 64)
 [void](Num $velocityAlpha.Text '速度平滑' 0.01 1);[void](Num $maxSpeed.Text '最大目标速度' 50 10000)
 [void](Num $idleFps.Text '闲置推理FPS' 1 180);[void](Num $activeFps.Text '触发推理FPS' 1 180)
 [void](Num $crosshairRadius.Text '准星搜索半径' 4 200);[void](Num $crosshairMinPixels.Text '准星最少像素' 1 100)
 foreach($pair in @(@($crosshairHMin.Text,'Hmin',0,179),@($crosshairHMax.Text,'Hmax',0,179),@($crosshairSMin.Text,'Smin',0,255),@($crosshairSMax.Text,'Smax',0,255),@($crosshairVMin.Text,'Vmin',0,255),@($crosshairVMax.Text,'Vmax',0,255),@($crosshairR.Text,'RGB R',0,255),@($crosshairG.Text,'RGB G',0,255),@($crosshairB.Text,'RGB B',0,255),@($crosshairRgbTolerance.Text,'RGB容差',0,442))){[void](Num $pair[0] $pair[1] $pair[2] $pair[3])}
 if((Num $crosshairSMin.Text 'Smin' 0 255) -gt (Num $crosshairSMax.Text 'Smax' 0 255) -or (Num $crosshairVMin.Text 'Vmin' 0 255) -gt (Num $crosshairVMax.Text 'Vmax' 0 255)){throw '准星 HSV 的 S/V 最小值不能大于最大值。'}
 $classValues=@()
 for($i=0;$i-lt7;$i++){
  $row=$classGrid.Rows[$i]
  $priority=[int](Num $row.Cells['Priority'].Value "类别$i优先级" 1 1000)
  $x=Num $row.Cells['X'].Value "类别$i X位置" 0 1;$y=Num $row.Cells['Y'].Value "类别$i Y位置" 0 1
  $cf=Num $row.Cells['Confidence'].Value "类别$i置信度" 0 1
  $classValues+=@([pscustomobject]@{enabled=[bool]$row.Cells['Enabled'].Value;priority=$priority;x=$x;y=$y;confidence=$cf})
 }
 $o=[ordered]@{receiver_ip=$ip.Text;port=[int]$port.Text;roi=[int]$roi.SelectedItem;model_size=[int]$modelSize.SelectedItem;idle_inference_fps=[int]$idleFps.Text;active_inference_fps=[int]$activeFps.Text;ov_queue_priority=[string]$queuePriority.SelectedItem;ov_queue_throttle=[string]$queueThrottle.SelectedItem;crosshair_mode=[string]$crosshairMode.SelectedItem;crosshair_search_radius=[int]$crosshairRadius.Text;crosshair_min_pixels=[int]$crosshairMinPixels.Text;crosshair_h_min=[int]$crosshairHMin.Text;crosshair_h_max=[int]$crosshairHMax.Text;crosshair_s_min=[int]$crosshairSMin.Text;crosshair_s_max=[int]$crosshairSMax.Text;crosshair_v_min=[int]$crosshairVMin.Text;crosshair_v_max=[int]$crosshairVMax.Text;crosshair_rgb_r=[int]$crosshairR.Text;crosshair_rgb_g=[int]$crosshairG.Text;crosshair_rgb_b=[int]$crosshairB.Text;crosshair_rgb_tolerance=[int]$crosshairRgbTolerance.Text;capture=[string]$capture.SelectedItem;buffers=[int]$buffers.SelectedItem;backend=[string]$backend.SelectedItem;requests=[int]$requests.SelectedItem;gpu_input=[bool]$gpuInput.Checked;gpu_input_version=1;ov_remote=[bool]$gpuInput.Checked;ov_async=[bool]$gpuInput.Checked;ov_input='fp32';preview=[bool]$preview.Checked;model=$model.Text;kp_x=$kpx.Text;ki_x=$kix.Text;kd_x=$kdx.Text;kp_y=$kpy.Text;ki_y=$kiy.Text;kd_y=$kdy.Text;deadzone=$dead.Text;max_move=$maxMove.Text;smooth=$smooth.Text;confidence=$confidence.Text;derivative_filter_ms=$derivative.Text;prediction_enabled=[bool]$prediction.Checked;latency_comp_ms=$latency.Text;max_prediction_ms=$maxPrediction.Text;max_lead_px=$maxLead.Text;velocity_alpha=$velocityAlpha.Text;max_target_speed=$maxSpeed.Text;hotkey=[string]$hotkey.Text;hotkey_mode=[string]$hotkeyMode.SelectedItem;crosshair_enabled=[bool]$crosshair.Checked;output_mode=[string]$outputMode.SelectedItem;makcu_port=$makcuPort.Text;makcu_baud=[string]$makcuBaud.SelectedItem}
 for($i=0;$i-lt7;$i++){$o["class${i}_enabled"]=$classValues[$i].enabled;$o["class${i}_priority"]=[string]$classValues[$i].priority;$o["class${i}_x"]=[string]$classValues[$i].x;$o["class${i}_y"]=[string]$classValues[$i].y;$o["class${i}_confidence"]=[string]$classValues[$i].confidence}
 ($o|ConvertTo-Json -Depth 5)|Set-Content -LiteralPath $cfgPath -Encoding UTF8
 $lines=New-Object 'System.Collections.Generic.List[string]'
 $lines.Add('[global]');$lines.Add('roi='+[string]$roi.SelectedItem);$lines.Add('crosshair_enabled='+[string][int]$crosshair.Checked);$lines.Add('idle_inference_fps='+$idleFps.Text);$lines.Add('active_inference_fps='+$activeFps.Text)
 $modeMap=@{'sampled-hsv'=0;'manual-hsv'=1;'manual-rgb'=2};$lines.Add('[crosshair]');$lines.Add('mode='+[string]$modeMap[[string]$crosshairMode.SelectedItem]);$lines.Add('search_radius='+$crosshairRadius.Text);$lines.Add('min_pixels='+$crosshairMinPixels.Text);foreach($pair in @(@('h_min',$crosshairHMin.Text),@('h_max',$crosshairHMax.Text),@('s_min',$crosshairSMin.Text),@('s_max',$crosshairSMax.Text),@('v_min',$crosshairVMin.Text),@('v_max',$crosshairVMax.Text),@('rgb_r',$crosshairR.Text),@('rgb_g',$crosshairG.Text),@('rgb_b',$crosshairB.Text),@('rgb_tolerance',$crosshairRgbTolerance.Text))){$lines.Add($pair[0]+'='+$pair[1])}
 $lines.Add('[pid]')
 foreach($pair in @(@('kp_x',$kpx.Text),@('ki_x',$kix.Text),@('kd_x',$kdx.Text),@('kp_y',$kpy.Text),@('ki_y',$kiy.Text),@('kd_y',$kdy.Text),@('deadzone',$dead.Text),@('max_move',$maxMove.Text),@('smooth',$smooth.Text),@('min_confidence',$confidence.Text),@('derivative_filter_ms',$derivative.Text),@('prediction_enabled',[string][int]$prediction.Checked),@('latency_comp_ms',$latency.Text),@('max_prediction_ms',$maxPrediction.Text),@('max_lead_px',$maxLead.Text),@('velocity_alpha',$velocityAlpha.Text),@('max_target_speed',$maxSpeed.Text))){$lines.Add($pair[0]+'='+$pair[1])}
 $lines.Add('[classes]')
 for($i=0;$i-lt7;$i++){$c=$classValues[$i];$lines.Add("class${i}_enabled="+[string][int]$c.enabled);$lines.Add("class${i}_priority="+[string]$c.priority);$lines.Add("class${i}_x="+[string]$c.x);$lines.Add("class${i}_y="+[string]$c.y);$lines.Add("class${i}_confidence="+[string]$c.confidence)}
 $tmp=$runtimePath+'.tmp';[IO.File]::WriteAllLines($tmp,$lines,[Text.Encoding]::ASCII);Move-Item -LiteralPath $tmp -Destination $runtimePath -Force
}

$xg=New-Object Windows.Forms.GroupBox;$xg.Text='准星识别（参考准星找色 V2：采样 HSV / 手动 HSV / 手动 RGB；参数实时生效）';$xg.SetBounds(15,660,1010,130);$form.Controls.Add($xg)
$crosshair=C $xg '启用' $cfg.crosshair_enabled 15 25 65
[void](L $xg '模式' 90 29 40);$crosshairMode=S $xg @('sampled-hsv','manual-hsv','manual-rgb') $cfg.crosshair_mode 130 25 125
[void](L $xg '半径' 265 29 40);$crosshairRadius=T $xg $cfg.crosshair_search_radius 305 25 45
[void](L $xg '最少像素' 365 29 65);$crosshairMinPixels=T $xg $cfg.crosshair_min_pixels 430 25 45
[void](L $xg 'Hmin' 490 29 40);$crosshairHMin=T $xg $cfg.crosshair_h_min 530 25 40
[void](L $xg 'Hmax' 580 29 40);$crosshairHMax=T $xg $cfg.crosshair_h_max 620 25 40
[void](L $xg 'Smin' 670 29 40);$crosshairSMin=T $xg $cfg.crosshair_s_min 710 25 40
[void](L $xg 'Smax' 760 29 40);$crosshairSMax=T $xg $cfg.crosshair_s_max 800 25 40
[void](L $xg 'Vmin' 850 29 40);$crosshairVMin=T $xg $cfg.crosshair_v_min 890 25 40
[void](L $xg 'Vmax' 15 68 40);$crosshairVMax=T $xg $cfg.crosshair_v_max 55 64 40
[void](L $xg 'RGB R/G/B' 120 68 80);$crosshairR=T $xg $cfg.crosshair_rgb_r 200 64 40;$crosshairG=T $xg $cfg.crosshair_rgb_g 245 64 40;$crosshairB=T $xg $cfg.crosshair_rgb_b 290 64 40
[void](L $xg 'RGB容差' 350 68 65);$crosshairRgbTolerance=T $xg $cfg.crosshair_rgb_tolerance 415 64 45
[void](L $xg 'F8：仅采样模式；HSV 色相支持 179→0 环绕。搜索只扫描中心圆形小区域。' 490 68 510)

$start=New-Object Windows.Forms.Button;$start.Text='启动主机推理';$start.SetBounds(16,800,155,40);$form.Controls.Add($start)
$stop=New-Object Windows.Forms.Button;$stop.Text='停止推理';$stop.SetBounds(180,800,110,40);$form.Controls.Add($stop)
$test=New-Object Windows.Forms.Button;$test.Text='测试输出设备';$test.SetBounds(300,800,150,40);$form.Controls.Add($test)
$apply=New-Object Windows.Forms.Button;$apply.Text='实时应用参数';$apply.SetBounds(460,800,150,40);$form.Controls.Add($apply)
$status=L $form '状态：未启动' 625 808 390
$diag=New-Object Windows.Forms.GroupBox;$diag.Text='实时诊断';$diag.SetBounds(15,850,1010,90);$form.Controls.Add($diag)
$physical=L $diag '全局输入：-' 15 25 190;$core=L $diag '核心热键状态：-' 210 25 180;$targetState=L $diag '目标：-' 400 25 170;$udpState=L $diag '输出：-' 580 25 410
$summary=L $diag '启用实时调参后，修改 PID/类别/ROI/准星并点击“实时应用参数”，无需重启推理。模型、后端、热键需下次启动。' 15 55 970
[void](L $form '关键日志（自动读取 logs/perf_*.txt）：' 15 950 600)
$debug=New-Object Windows.Forms.TextBox;$debug.SetBounds(15,975,1010,205);$debug.Multiline=$true;$debug.ReadOnly=$true;$debug.ScrollBars='Both';$debug.WordWrap=$false;$debug.Font=New-Object Drawing.Font('Consolas',8);$form.Controls.Add($debug)

$start.Add_Click({
 try{
  if($script:child -and -not $script:child.HasExited){throw '推理已在运行。'}
  if(-not(Test-Path $exe)){throw '缺少 WGCMonitorROI.exe。'}
  if(-not(Test-Path $model.Text)){throw '找不到 ONNX 模型文件。'}
  if($model.Text.Contains([string][char]34)){throw '模型路径不能包含双引号。'}
  $selectedOutput=[string]$outputMode.SelectedItem
  if($selectedOutput -eq 'udp'){$addr=[Net.IPAddress]::None;if(-not [Net.IPAddress]::TryParse($ip.Text,[ref]$addr) -or $addr.AddressFamily -ne [Net.Sockets.AddressFamily]::InterNetwork){throw '副机 IPv4 地址无效。'};$p=[int](Num $port.Text 'UDP端口' 1 65535)}else{if( $makcuPort.Text -notmatch'^COM[1-9][0-9]*$'){throw 'MAKCU COM 端口格式无效，例如 COM5。'}}
  Save-Cfg
  $modelArg=[string][char]34+$model.Text+[string][char]34
  $argsList=@('--capture',[string]$capture.SelectedItem,'--roi',[string]$roi.SelectedItem,'--model',$modelArg,'--model-size',[string]$modelSize.SelectedItem,'--backend',[string]$backend.SelectedItem,'--ov-requests',[string]$requests.SelectedItem,'--ov-queue-priority',[string]$queuePriority.SelectedItem,'--ov-queue-throttle',[string]$queueThrottle.SelectedItem,'--dispatch','event','--wgc-buffers',[string]$buffers.SelectedItem,'--output-mode',$selectedOutput)
  if($gpuInput.Checked){if($backend.SelectedItem -ne 'openvino' -or [string]$requests.SelectedItem -ne '1'){throw 'GPU 原生输入要求 OpenVINO 且 1 Request。'};$argsList+=@('--ov-remote','--ov-async','--ov-input','fp32')}else{$argsList+='--host-input'}
  if($selectedOutput -eq 'udp'){$argsList+=@('--udp-ip',$ip.Text,'--udp-port',[string]$p)}else{$argsList+=@('--makcu-port',$makcuPort.Text,'--makcu-baud',[string]$makcuBaud.SelectedItem)}
  if($assist.Checked){$argsList+=@('--assist-arm','--assist-hotkey',[string]$hotkey.Text,'--assist-hotkey-mode',[string]$hotkeyMode.SelectedItem,'--pid-kp-x',$kpx.Text,'--pid-ki-x',$kix.Text,'--pid-kd-x',$kdx.Text,'--pid-kp-y',$kpy.Text,'--pid-ki-y',$kiy.Text,'--pid-kd-y',$kdy.Text,'--pid-deadzone',$dead.Text,'--pid-max',$maxMove.Text,'--pid-smooth',$smooth.Text)}
  if($crosshair.Checked){$argsList+='--crosshair-enable'}
  if($gpuInput.Checked -or -not$preview.Checked){$argsList+='--no-preview'}
  $psi=New-Object Diagnostics.ProcessStartInfo;$psi.FileName=$exe;$psi.WorkingDirectory=$root;$psi.Arguments=($argsList-join' ');$psi.UseShellExecute=$true;$psi.CreateNoWindow=$false;$psi.WindowStyle='Normal'
  $script:started=Get-Date;$script:child=[Diagnostics.Process]::Start($psi);$status.Text='运行中：'+$backend.SelectedItem+' / '+$requests.SelectedItem+' request';$debug.Text='WGCMonitorROI.exe '+$psi.Arguments
 }catch{[Windows.Forms.MessageBox]::Show($_.Exception.Message,'启动失败','OK','Error')|Out-Null}
})
$stop.Add_Click({Stop-Core;$status.Text='状态：已停止'})
$apply.Add_Click({try{Save-Cfg;if($script:child -and -not $script:child.HasExited){$status.Text='参数已写入，程序约 150ms 内热更新';$summary.Text='已热更新：PID、类别、ROI、准星 HSV/RGB、搜索半径、闲置/触发 FPS。模型尺寸/模型文件/后端/OpenVINO 队列优先级需重启推理。'}else{$status.Text='配置已保存，将在下次启动生效。'}}catch{[Windows.Forms.MessageBox]::Show($_.Exception.Message,'参数无效','OK','Error')|Out-Null}})
$test.Add_Click({try{if([string]$outputMode.SelectedItem-eq'makcu'){if( $makcuPort.Text -notmatch'^COM[1-9][0-9]*$'){throw 'MAKCU COM 端口格式无效，例如 COM5。'};$testArgs='--makcu-test --makcu-port '+$makcuPort.Text+' --makcu-baud '+[string]$makcuBaud.SelectedItem;Start-Process -FilePath $exe -ArgumentList $testArgs -WorkingDirectory $root -Wait|Out-Null;[Windows.Forms.MessageBox]::Show('连接测试已结束。请查看命令行中的 [MAKCU TEST] 或错误信息。','MAKCU 测试')|Out-Null}else{$p=[int](Num $port.Text 'UDP端口' 1 65535);$u=New-Object Net.Sockets.UdpClient;$packet='CSCTRL2|0|0|0|'+([DateTimeOffset]::UtcNow.ToUnixTimeMilliseconds());$b=[Text.Encoding]::ASCII.GetBytes($packet);[void]$u.Send($b,$b.Length,$ip.Text,$p);$u.Close();[Windows.Forms.MessageBox]::Show('手动诊断包已发送，不会移动鼠标。','UDP测试')|Out-Null}}catch{[Windows.Forms.MessageBox]::Show($_.Exception.Message,'输出设备测试失败')|Out-Null}})
function V([string]$line,[string]$key){$m=[regex]::Match($line,'(?:^|\s)'+[regex]::Escape($key)+'=([^\s|]+)');if($m.Success){return $m.Groups[1].Value};return '-'}
$timer=New-Object Windows.Forms.Timer;$timer.Interval=350
$timer.Add_Tick({
 try{
  $physical.Text='热键配置：'+[string]$hotkey.Text
  if($script:child -and $script:child.HasExited){$status.Text='推理进程已退出，代码 '+$script:child.ExitCode;$script:child=$null}
  if($script:started -eq [datetime]::MinValue){return}
  $dir=Join-Path $root 'logs';if(-not(Test-Path $dir)){return}
  $log=Get-ChildItem $dir -Filter 'perf_*.txt' -File -ErrorAction SilentlyContinue|Where-Object{$_.CreationTime-ge$script:started.AddSeconds(-2)}|Sort-Object LastWriteTime -Descending|Select-Object -First 1
  if(-not$log){return};$recent=@(Get-Content $log.FullName -Tail 80);$line=$recent|Where-Object{$_-match'^\[PERF\]'}|Select-Object -Last 1
  if($line){$rmb=V $line 'RMBHeld';$found=V $line 'TargetFound';$sent=V $line 'UDPPacketsSent';$noTarget=V $line 'UDPNoTargetSuppressed';$noMove=V $line 'UDPNoMoveSuppressed';$stale=V $line 'UDPStaleTargetSuppressed';$core.Text='核心热键状态：'+$rmb;$targetState.Text='目标：'+$(if($found-eq'1'){'有效'}else{'无'});if((V $line 'OutputMode')-eq'MAKCU_SERIAL'){$udpState.Text='MAKCU 排队 '+(V $line 'MakcuQueued')+' | 已写入 '+(V $line 'MakcuWritten')+' | 过期 '+(V $line 'MakcuExpired')+' | 错误 '+(V $line 'MakcuWriteErrors')}else{$udpState.Text='UDP发送 '+$sent+' | 无目标 '+$noTarget+' | 零移动 '+$noMove+' | 过期 '+$stale}
   $summary.Text='准星启用='+ (V $line 'CrosshairEnabled')+' | 已校准='+ (V $line 'CrosshairConfigured')+' | 检测到='+ (V $line 'CrosshairFound')+' | 准星像素='+ (V $line 'CrosshairPixels')+' | 推理限频='+ (V $line 'InferenceCapFPS')+' FPS | 限频跳过='+ (V $line 'InferenceRateSkipped')+' | 模型输入='+ (V $line 'ModelInputSize')
   $status.Text='运行中 | WGC '+(V $line 'WGCFrame/s')+'/s | 推理 '+(V $line 'Inference/s')+'/s | 推理耗时 '+(V $line 'Inference')+' | 输出错误 '+(V $line 'UDPSendErrors')}
  $debug.Text='日志：'+$log.Name+[Environment]::NewLine+(($recent|Where-Object{$_-match'^\[(INPUT|CONTROL|OUTPUT|CONFIG|CROSSHAIR|PERF|ERROR)\]'}|Select-Object -Last 12)-join([Environment]::NewLine+[Environment]::NewLine))
 }catch{}
})
$timer.Start()
$form.Add_FormClosing({$timer.Stop();Stop-Core;try{Save-Cfg}catch{}})
[void]$form.ShowDialog()