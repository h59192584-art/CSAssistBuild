#requires -Version 5.1
param([switch]$SelfTest)
# CSAssist V1.43 Receiver - latest valid UDP correction to MAKCU serial.
Add-Type -AssemblyName System.Windows.Forms
Add-Type -AssemblyName System.Drawing
[Windows.Forms.Application]::EnableVisualStyles()
$root=Split-Path -Parent $MyInvocation.MyCommand.Path
$cfg=Get-Content (Join-Path $root 'dual_config.json') -Raw -Encoding UTF8|ConvertFrom-Json
$source=@'
using System;
using System.Text;
using System.Net;
using System.Net.Sockets;
using System.IO.Ports;
using System.Threading;
using System.Globalization;
public sealed class CSAssistPacket {
 public long Sequence {get; private set;}
 public int Dx {get; private set;}
 public int Dy {get; private set;}
 public long SenderTimestampMs {get; private set;}
 public CSAssistPacket(long sequence,int dx,int dy,long senderTimestampMs){
  Sequence=sequence;Dx=dx;Dy=dy;SenderTimestampMs=senderTimestampMs;
 }
}
public sealed class CSAssistReceiver : IDisposable {
 private UdpClient udp; private SerialPort serial; private Thread thread;
 private volatile bool running,armed; private IPAddress allowedSender;
 private long lastSequence=-1; private DateTime lastArrival=DateTime.MinValue;
 private long received,accepted,dropped,moved,zero,stale,errors,coalesced;
 private string last="No packets yet",reason=""; private readonly object writeLock=new object();
 public bool Running{get{return running;}} public bool Armed{get{return armed;}}
 public long Received{get{return Interlocked.Read(ref received);}}
 public long Accepted{get{return Interlocked.Read(ref accepted);}}
 public long Dropped{get{return Interlocked.Read(ref dropped);}}
 public long Moved{get{return Interlocked.Read(ref moved);}}
 public long Zero{get{return Interlocked.Read(ref zero);}}
 public long Stale{get{return Interlocked.Read(ref stale);}}
 public long Coalesced{get{return Interlocked.Read(ref coalesced);}}
 public long Errors{get{return Interlocked.Read(ref errors);}}
 public static CSAssistPacket ChooseNewest(CSAssistPacket current,CSAssistPacket candidate){
  if(current==null)return candidate;
  if(candidate==null)return current;
  return candidate.Sequence>current.Sequence?candidate:current;
 }
 private bool TryDecode(byte[] data,IPEndPoint remote,out CSAssistPacket packet){
  packet=null;
  if(data.Length>128||!remote.Address.Equals(allowedSender)){
   Interlocked.Increment(ref dropped);
   Interlocked.Exchange(ref last,"Dropped: sender IP or packet length mismatch; src="+remote.Address);
   return false;
  }
  string[] p=Encoding.ASCII.GetString(data).Split('|');long seq,stamp;int dx,dy;
  if(p.Length!=5||p[0]!="CSCTRL2"||
     !Int64.TryParse(p[1],NumberStyles.Integer,CultureInfo.InvariantCulture,out seq)||
     !Int32.TryParse(p[2],NumberStyles.Integer,CultureInfo.InvariantCulture,out dx)||
     !Int32.TryParse(p[3],NumberStyles.Integer,CultureInfo.InvariantCulture,out dy)||
     !Int64.TryParse(p[4],NumberStyles.Integer,CultureInfo.InvariantCulture,out stamp)||
     seq<0||dx<-32767||dx>32767||dy<-32767||dy>32767){
   Interlocked.Increment(ref dropped);
   Interlocked.Exchange(ref last,"Dropped: invalid CSCTRL2 or int16 movement range");
   return false;
  }
  packet=new CSAssistPacket(seq,dx,dy,stamp);
  return true;
 }
 public string Last{get{return Interlocked.CompareExchange(ref last,null,null);}}
 public void SetArmed(bool value){if(!running){armed=false;return;}armed=value;reason=value?"":"Hardware output DISARMED by user";Interlocked.Exchange(ref last,value?"Hardware output ARMED by user":reason);}
 public void Start(string senderIp,string localIp,int port,string comName,int baud){
  if(running)throw new InvalidOperationException("Receiver already running.");
  allowedSender=IPAddress.Parse(senderIp);
  serial=new SerialPort(comName,baud,Parity.None,8,StopBits.One);serial.Handshake=Handshake.None;serial.Encoding=Encoding.ASCII;serial.WriteTimeout=120;serial.ReadTimeout=80;
  try{serial.Open();udp=new UdpClient(new IPEndPoint(IPAddress.Parse(localIp),port));udp.Client.ReceiveTimeout=180;}
  catch{if(udp!=null){udp.Close();udp=null;}if(serial!=null){try{if(serial.IsOpen)serial.Close();}catch{}serial.Dispose();serial=null;}throw;}
  lastSequence=-1;lastArrival=DateTime.MinValue;Interlocked.Exchange(ref received,0);Interlocked.Exchange(ref accepted,0);Interlocked.Exchange(ref dropped,0);Interlocked.Exchange(ref moved,0);Interlocked.Exchange(ref zero,0);Interlocked.Exchange(ref stale,0);Interlocked.Exchange(ref errors,0);Interlocked.Exchange(ref coalesced,0);
  reason="";armed=true;running=true;thread=new Thread(Loop);thread.IsBackground=true;thread.Name="CSAssist V1.43 UDP receiver";thread.Start();Interlocked.Exchange(ref last,"Serial port open. Armed.");
 }
 private void Loop(){
  while(running){
   try{
    IPEndPoint remote=new IPEndPoint(IPAddress.Any,0);
    byte[] data=udp.Receive(ref remote);Interlocked.Increment(ref received);
    CSAssistPacket newest;
    if(!TryDecode(data,remote,out newest))continue;
    int coalescedBatch=0;
    // Serial writes may be slower than packet arrival. Drain the socket queue
    // and keep only the newest valid correction instead of replaying stale
    // relative mouse commands one by one.
    while(running&&udp.Available>0){
     IPEndPoint nextRemote=new IPEndPoint(IPAddress.Any,0);
     byte[] nextData=udp.Receive(ref nextRemote);Interlocked.Increment(ref received);
     CSAssistPacket candidate;
     if(!TryDecode(nextData,nextRemote,out candidate))continue;
     newest=ChooseNewest(newest,candidate);
     coalescedBatch++;
    }
    if(coalescedBatch>0)Interlocked.Add(ref coalesced,coalescedBatch);
    DateTime now=DateTime.UtcNow;
    if(newest.Sequence<=lastSequence&&(now-lastArrival).TotalMilliseconds<500){
     Interlocked.Increment(ref stale);Interlocked.Exchange(ref last,"Stale packet seq="+newest.Sequence);continue;
    }
    // Permit a sender restart after an idle gap, while rejecting reordered
    // packets during normal operation.
    if(newest.Sequence<=lastSequence)lastSequence=-1;
    lastArrival=now;lastSequence=newest.Sequence;Interlocked.Increment(ref accepted);
    string msg=DateTime.Now.ToString("HH:mm:ss.fff",CultureInfo.InvariantCulture)+
     " src="+remote.Address+" seq="+newest.Sequence+" dx="+newest.Dx+" dy="+newest.Dy+
     " coalesced="+coalescedBatch;
    if(!armed){Interlocked.Exchange(ref last,msg+" [DISARMED: "+reason+"]");continue;}
    if(newest.Dx==0&&newest.Dy==0){Interlocked.Increment(ref zero);Interlocked.Exchange(ref last,msg+" [ZERO: no serial write]");continue;}
    lock(writeLock){
     if(!armed){Interlocked.Exchange(ref last,msg+" [DISARMED]");continue;}
     serial.Write(String.Format(CultureInfo.InvariantCulture,"km.move({0},{1})\r",newest.Dx,newest.Dy));
    }
    Interlocked.Increment(ref moved);Interlocked.Exchange(ref last,msg+" [SERIAL SENT]");
   }catch(SocketException ex){if(running&&ex.SocketErrorCode!=SocketError.TimedOut){Interlocked.Increment(ref errors);Interlocked.Exchange(ref last,"UDP socket error: "+ex.Message);}}
    catch(ObjectDisposedException){break;}
    catch(Exception ex){Interlocked.Increment(ref errors);armed=false;reason="AUTO-DISARM: "+ex.GetType().Name+": "+ex.Message;Interlocked.Exchange(ref last,reason);}
  }
 }
 public void Stop(){armed=false;running=false;if(udp!=null){udp.Close();udp=null;}if(thread!=null&&Thread.CurrentThread!=thread){thread.Join(900);thread=null;}if(serial!=null){lock(writeLock){try{if(serial.IsOpen)serial.Close();}finally{serial.Dispose();serial=null;}}}}
 public void Dispose(){Stop();}
}
'@
Add-Type -ReferencedAssemblies @('System.dll') -TypeDefinition $source -Language CSharp
if($SelfTest){
 $older=New-Object CSAssistPacket -ArgumentList @(100,1,2,1000)
 $newer=New-Object CSAssistPacket -ArgumentList @(101,3,4,1010)
 $chosen=[CSAssistReceiver]::ChooseNewest($older,$newer)
 if($chosen.Sequence -ne 101 -or $chosen.Dx -ne 3 -or $chosen.Dy -ne 4){throw "Receiver latest-packet selection regression failed"}
 Write-Output "Receiver latest-packet selection self-test passed."
 exit 0
}
$script:r=New-Object CSAssistReceiver
$script:log=Join-Path $root ('logs\receiver_'+(Get-Date -Format 'yyyyMMdd_HHmmss')+'.txt');New-Item -ItemType Directory -Force -Path (Split-Path $script:log)|Out-Null
function Log([string]$s){('{0} {1}' -f (Get-Date -Format 'HH:mm:ss.fff'),$s)|Add-Content -LiteralPath $script:log -Encoding UTF8}
function Label($p,$t,$x,$y,$w=100){$a=New-Object Windows.Forms.Label;$a.Text=$t;$a.SetBounds($x,$y,$w,24);$p.Controls.Add($a);return $a}
function Box($p,$t,$x,$y,$w=150){$a=New-Object Windows.Forms.TextBox;$a.Text=$t;$a.SetBounds($x,$y,$w,26);$p.Controls.Add($a);return $a}
$form=New-Object Windows.Forms.Form;$form.Text='CSAssist V1.43 | 副机 UDP / MAKCU 接收器';$form.ClientSize=New-Object Drawing.Size(830,500);$form.StartPosition='CenterScreen';$form.Font=New-Object Drawing.Font('Microsoft YaHei UI',9)
$net=New-Object Windows.Forms.GroupBox;$net.Text='直连网线网络（无 Token）';$net.SetBounds(15,15,800,115);$form.Controls.Add($net)
[void](Label $net '主机 IPv4' 15 35 100);$sender=Box $net $cfg.sender_ip 115 31 155
[void](Label $net '副机 IPv4' 290 35 100);$local=Box $net $cfg.receiver_ip 390 31 155
[void](Label $net 'UDP端口' 570 35 75);$port=Box $net $cfg.port 645 31 100
[void](Label $net '只接收指定主机 IPv4 的 CSCTRL2 数据包；不使用 Token。' 15 78 750)
$device=New-Object Windows.Forms.GroupBox;$device.Text='MAKCU 透传盒子串口（真实输出）';$device.SetBounds(15,142,800,105);$form.Controls.Add($device)
[void](Label $device '串口' 15 37 55);$com=Box $device $cfg.serial_port 70 32 100
[void](Label $device '波特率' 195 37 75);$baud=New-Object Windows.Forms.ComboBox;$baud.SetBounds(270,33,140,27);$baud.DropDownStyle='DropDownList';[void]$baud.Items.AddRange(@('115200','4000000'));$baud.SelectedIndex=$baud.Items.IndexOf([string]$cfg.serial_baud);if($baud.SelectedIndex-lt 0){$baud.SelectedIndex=1};$device.Controls.Add($baud)
[void](Label $device '启动即 Armed；仅非零 dx/dy 才执行 km.move。' 455 37 320)
[void](Label $device '接收范围为 int16 安全边界（±32767），不再限制为 ±30。' 15 76 750)
$start=New-Object Windows.Forms.Button;$start.Text='启动接收器';$start.SetBounds(16,264,145,42);$form.Controls.Add($start)
$stop=New-Object Windows.Forms.Button;$stop.Text='停止 / 关闭串口';$stop.SetBounds(172,264,150,42);$form.Controls.Add($stop)
$arm=New-Object Windows.Forms.CheckBox;$arm.Text='硬件输出已启用（取消勾选立即解除）';$arm.Checked=$false;$arm.Enabled=$false;$arm.SetBounds(345,269,430,32);$form.Controls.Add($arm)
$state=Label $form '状态：未启动' 16 322 790
$counter=Label $form '收到: 0 接受: 0 已发送串口: 0 零位移: 0 丢弃: 0 过期: 0 错误: 0' 16 352 790
$last=Label $form '最近收包：尚无' 16 382 790
$info=New-Object Windows.Forms.TextBox;$info.SetBounds(16,414,798,72);$info.Multiline=$true;$info.ReadOnly=$true;$info.Text="协议：CSCTRL2|seq|dx|dy|timestamp"+[Environment]::NewLine+"接收队列会合并积压包，只写入最新有效指令；零位移包不写串口。启动即 Armed。";$form.Controls.Add($info)
$script:sync=$false
$start.Add_Click({
 try{
  if($script:r.Running){throw '接收器已经运行。'}
  $s=[Net.IPAddress]::None;$l=[Net.IPAddress]::None
  if(-not[Net.IPAddress]::TryParse($sender.Text,[ref]$s)-or$s.AddressFamily-ne[Net.Sockets.AddressFamily]::InterNetwork){throw '主机 IPv4 地址无效。'}
  if(-not[Net.IPAddress]::TryParse($local.Text,[ref]$l)-or$l.AddressFamily-ne[Net.Sockets.AddressFamily]::InterNetwork){throw '副机 IPv4 地址无效。'}
  $p=0;if(-not[int]::TryParse($port.Text,[ref]$p)-or$p-lt 1-or$p-gt 65535){throw 'UDP端口无效。'}
  $script:r.Start($sender.Text,$local.Text,$p,$com.Text,[int]$baud.SelectedItem)
  $script:sync=$true;$arm.Checked=$true;$script:sync=$false;$arm.Enabled=$true;$state.Text='状态：Serial port open. Armed.';Log ('Started '+$com.Text+' @ '+$baud.SelectedItem)
 }catch{$script:sync=$false;[Windows.Forms.MessageBox]::Show($_.Exception.Message,'启动失败','OK','Error')|Out-Null}
})
$stop.Add_Click({$script:r.Stop();$script:sync=$true;$arm.Checked=$false;$script:sync=$false;$arm.Enabled=$false;$state.Text='状态：已停止，串口已关闭';Log 'Stopped / serial closed'})
$arm.Add_CheckedChanged({if($script:sync){return};if(-not$script:r.Running){return};$script:r.SetArmed([bool]$arm.Checked);$state.Text=if($arm.Checked){'状态：监听中 / Armed'}else{'状态：监听中 / Disarmed'};Log $state.Text})
$timer=New-Object Windows.Forms.Timer;$timer.Interval=250
$timer.Add_Tick({
 if(-not$script:r.Running){return};$r=$script:r
 $counter.Text='收到: '+$r.Received+' 接受: '+$r.Accepted+' 已发送串口: '+$r.Moved+' 合并旧包: '+$r.Coalesced+' 零位移: '+$r.Zero+' 丢弃: '+$r.Dropped+' 过期: '+$r.Stale+' 错误: '+$r.Errors
 $last.Text='最近收包：'+$r.Last
 if($arm.Checked -and -not$r.Armed){$script:sync=$true;$arm.Checked=$false;$script:sync=$false;$state.Text='状态：输出已自动解除，请检查最近收包和日志';Log ('AUTO-DISARM '+$r.Last)}
})
$timer.Start()
$form.Add_FormClosing({$timer.Stop();$script:r.Stop();Log 'Window closed; serial closed'})
[void]$form.ShowDialog()