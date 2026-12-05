using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Management;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Documents;
using System.Windows.Input;
using System.Windows.Media;
using System.Windows.Shapes;
using System.Windows.Threading;
using Microsoft.Win32;
using IOPath=System.IO.Path;
namespace CSAssist.Desktop {
 internal static class Program {
  static readonly object logLock=new object();
  internal static string LogException(string host,Exception e,string where){try{lock(logLock){var folder=IOPath.Combine(host,"logs");Directory.CreateDirectory(folder);var path=IOPath.Combine(folder,"desktop-errors.log");if(File.Exists(path)&&new FileInfo(path).Length>4*1024*1024){var previous=path+".previous";if(File.Exists(previous))File.Delete(previous);File.Move(path,previous);}File.AppendAllText(path,DateTime.Now.ToString("o")+" ["+where+"]"+Environment.NewLine+e.ToString()+Environment.NewLine+Environment.NewLine,new UTF8Encoding(false));return path;}}catch{return null;}}

  [STAThread] public static int Main(string[] args){try{if(args.Contains("--self-test")){Settings.SelfTest();Settings.ReliabilitySelfTest();ModelInfo.SelfTest();Telemetry.SelfTest();Calibration.SelfTest();PerformanceStudy.SelfTest();PuzzleJson.SelfTest();PracticeClickGate.SelfTest();PracticeGeometry.SelfTest();MainWindow.StartupUiSelfTest();return 0;}bool first;using(var m=new Mutex(true,"Local\\CSAssist.Desktop.V210",out first)){if(!first){MessageBox.Show("控制台已运行。","CSAssist");return 0;}var app=new Application();return app.Run(new MainWindow());}}catch(Exception e){var root=AppDomain.CurrentDomain.BaseDirectory;var host=IOPath.Combine(root,"Host");if(!Directory.Exists(host))host=root;LogException(host,e,"Main");Console.Error.WriteLine(e.ToString());if(!args.Contains("--self-test"))MessageBox.Show(e.Message,"CSAssist 启动失败");return 1;}}
 }
 internal sealed class Telemetry {
  public DateTime At=DateTime.Now;public Dictionary<string,string> Fields=new Dictionary<string,string>();
  public string Get(string k){string v;return Fields.TryGetValue(k,out v)?v:"—";}
  public double Number(string k){double d;return double.TryParse(Get(k).Replace("ms",""),NumberStyles.Float,CultureInfo.InvariantCulture,out d)&&!double.IsNaN(d)&&!double.IsInfinity(d)?d:double.NaN;}
  public static Telemetry Parse(string line){var t=new Telemetry();foreach(string f in line.Substring(7).Split('|')){int p=f.IndexOf('=');if(p>0)t.Fields[f.Substring(0,p).Trim()]=f.Substring(p+1).Trim();}return t;}
  public static void SelfTest(){var t=Parse("[PERF] WGCFrame/s=180 | Inference/s=60 | Inference=7.5ms | Provider=OpenVINO GPU");if(t.Number("Inference")!=7.5||t.Get("Provider")!="OpenVINO GPU")throw new Exception("telemetry parse");if(!double.IsNaN(Parse("[PERF] Inference=Infinity").Number("Inference")))throw new Exception("nonfinite telemetry");}
 }
 internal sealed class MainWindow:Window {
  readonly string root,host,profiles,config,ini;readonly Dictionary<string,Control> edits=new Dictionary<string,Control>();
  Dictionary<string,string> lastSaved,previousSaved,startedSettings; readonly ConcurrentQueue<Tuple<int,string>> messages=new ConcurrentQueue<Tuple<int,string>>();readonly List<Telemetry> history=new List<Telemetry>();readonly Queue<string> logLines=new Queue<string>();
  int queuedMessages, droppedMessages, sessionGeneration, inspectionGeneration;
  Process child; EventWaitHandle stopEvent; int revision=Environment.TickCount&0x3fffffff,pendingRevision; DateTime pendingAt,stopAt;bool stopping,closing,dark,gpuBusy,starting; DateTime gpuAt; DateTime? sampleUntil; readonly List<Telemetry> sample=new List<Telemetry>();
  readonly DispatcherTimer timer=new DispatcherTimer{Interval=TimeSpan.FromMilliseconds(350)}; readonly TabControl tabs=new TabControl{TabStripPlacement=Dock.Left};
  TextBlock status,modelStatus,applyStatus,gpuStatus,perfDetails,profileStatus,sampleStatus;TextBox logBox;ComboBox profileList;Canvas graph;Button startButton,stopButton;readonly Dictionary<string,TextBlock> metrics=new Dictionary<string,TextBlock>();
  PerformanceStudy study; PerformanceStudy.Result measured; TextBlock studyStatus,studyDetails; ComboBox studyDuration,benchmarkLimit; TextBlock permissionStatus; int sessionBenchmark=0; bool configRecoveryRequired; DateTime lastMonitorError;
  static readonly CultureInfo C=CultureInfo.InvariantCulture;
  public MainWindow(string testRoot=null){root=(testRoot??AppDomain.CurrentDomain.BaseDirectory).TrimEnd(System.IO.Path.DirectorySeparatorChar);host=Directory.Exists(IOPath.Combine(root,"Host"))?IOPath.Combine(root,"Host"):root;profiles=IOPath.Combine(root,"Profiles");config=IOPath.Combine(host,"dual_config.json");ini=IOPath.Combine(host,"runtime_params.ini");Directory.CreateDirectory(profiles);
   try{lastSaved=Settings.Read(config,host);var err=Settings.Validate(lastSaved);if(err!=null)throw new InvalidDataException(err);}catch(Exception e){lastSaved=Settings.Defaults(host);configRecoveryRequired=true;Program.LogException(host,e,"ReadConfig");MessageBox.Show("原配置无法加载，已保留原文件。请检查参数并明确点击保存 / 应用后才能启动。\n"+e.Message,"配置恢复");}
   previousSaved=new Dictionary<string,string>(lastSaved);lastSaved["assist_enabled"]="false";
   Title="CSAssist 5.0.3 | 控制台";Width=1120;Height=820;MinWidth=840;MinHeight=580;WindowStartupLocation=WindowStartupLocation.CenterScreen;FontFamily=new FontFamily("Microsoft YaHei UI, Segoe UI");FontSize=14;
   var shell=new DockPanel{LastChildFill=true};Content=shell;var header=new StackPanel{Orientation=Orientation.Horizontal,Margin=new Thickness(16,10,16,10)};DockPanel.SetDock(header,Dock.Top);shell.Children.Add(header);
   header.Children.Add(new TextBlock{Text="CSAssist  5.0.3",FontSize=24,FontWeight=FontWeights.SemiBold,VerticalAlignment=VerticalAlignment.Center,Margin=new Thickness(0,0,20,0)});
   startButton=Btn("启动推理",(Func<Task>)Start);stopButton=Btn("停止",()=>Stop());header.Children.Add(startButton);header.Children.Add(stopButton);header.Children.Add(Btn("保存 / 应用",()=>Apply()));header.Children.Add(Btn("主题",()=>{dark=!dark;Theme();}));
   status=new TextBlock{Text="就绪",TextWrapping=TextWrapping.Wrap,VerticalAlignment=VerticalAlignment.Center,Margin=new Thickness(10,0,0,0),MaxWidth=260};header.Children.Add(status);
   var footer=new TextBlock{Text="F5 启动 / F6 停止 / Ctrl+S 保存  ·  类别快捷键可即时切换目标类别；标有 实时 的参数可热更新",Margin=new Thickness(16,8,16,8),TextWrapping=TextWrapping.Wrap};DockPanel.SetDock(footer,Dock.Bottom);shell.Children.Add(footer);shell.Children.Add(tabs);
   BuildOverview();BuildSettings();BuildProfiles();BuildCalibration();BuildPerformance();BuildAccessibilityPractice();BuildHelp();LoadEdits(lastSaved);RefreshProfiles();Theme();UpdateButtons();timer.Tick+=(s,e)=>Tick();if(testRoot==null)timer.Start();PreviewKeyDown+=KeyHandler;Closing+=OnClosing;
  }
  void Theme(){var bg=dark?Color.FromRgb(22,27,36):Color.FromRgb(242,245,249);var fg=dark?Colors.WhiteSmoke:Color.FromRgb(24,36,53);Background=new SolidColorBrush(bg);Foreground=new SolidColorBrush(fg); // Native input controls keep system colors for contrast.
   tabs.Background=new SolidColorBrush(dark?Color.FromRgb(35,42,55):Colors.White);foreach(TabItem item in tabs.Items){if(item.Content is ScrollViewer sc&&sc.Content is Panel p){p.Background=Background;p.SetValue(TextElement.ForegroundProperty,Foreground);}}}
  Button Btn(string t,Action action){var b=new Button{Content=t,MinHeight=36,Padding=new Thickness(13,5,13,5),Margin=new Thickness(0,0,7,5),FontSize=14};b.Click+=(s,e)=>{try{action();}catch(Exception ex){Error(ex);}};return b;}
  Button Btn(string t,Func<Task> action){var b=new Button{Content=t,MinHeight=36,Padding=new Thickness(13,5,13,5),Margin=new Thickness(0,0,7,5),FontSize=14};b.Click+=async(s,e)=>{try{await action();}catch(Exception ex){Error(ex);}};return b;}
  TextBlock Txt(string t,int size=14){return new TextBlock{Text=t,FontSize=size,TextWrapping=TextWrapping.Wrap,Margin=new Thickness(0,3,0,8)};}
  StackPanel Page(string name,string title,string sub){var p=new StackPanel{Margin=new Thickness(22,15,22,20)};p.Children.Add(new TextBlock{Text=title,FontSize=24,FontWeight=FontWeights.SemiBold,Margin=new Thickness(0,0,0,6)});p.Children.Add(Txt(sub));tabs.Items.Add(new TabItem{Header=new TextBlock{Text=name,Margin=new Thickness(10,12,10,12)},Content=new ScrollViewer{Content=p,VerticalScrollBarVisibility=ScrollBarVisibility.Auto,HorizontalScrollBarVisibility=ScrollBarVisibility.Disabled}});return p;}
  static string PermissionLabel(){using(var id=System.Security.Principal.WindowsIdentity.GetCurrent()){return new System.Security.Principal.WindowsPrincipal(id).IsInRole(System.Security.Principal.WindowsBuiltInRole.Administrator)?"管理员令牌":"普通用户令牌";}}
  void BuildOverview(){var p=Page("运行总览","运行总览","常用操作与实时运行状态。性能数字来自核心程序，而不是预估值。");var grid=new System.Windows.Controls.Primitives.UniformGrid{Columns=2};foreach(var pair in new[]{new[]{"WGCFrame/s","采集 FPS"},new[]{"Inference/s","推理 FPS"},new[]{"Inference","推理耗时"},new[]{"InferEndAge","完成时画面年龄"},new[]{"V3EffectiveLatencyMs","当前选定内置延迟 (ms)"},new[]{"V3LatencySamples","自动延迟样本数"},new[]{"V3LatencyState","延迟统计状态"},new[]{"V3AutoLatencyMs","最新自动总延迟 (ms)"},new[]{"V3SoftwareFrameAgeMs","最新有效软件帧龄 (ms)"},new[]{"V3SoftwareMedianMs","软件帧龄中位数（参考）"},new[]{"V3DownstreamLatencyMs","手动下游延迟 (ms)"},new[]{"V3ManualLatencyMs","手动 / 备用设置 (ms)"},new[]{"V3LastAppliedLatencyMs","上次实际使用延迟 (ms)"},new[]{"V3MaxStepLimit","自动单步限幅"},new[]{"MakcuPidRateLimitHz","直连 V3 输出上限 (Hz)"},new[]{"MakcuPidWriteHz","直连 V3 实际软件写入 (Hz)"}}){var b=new Border{BorderBrush=Brushes.LightSteelBlue,BorderThickness=new Thickness(1),CornerRadius=new CornerRadius(6),Padding=new Thickness(16),Margin=new Thickness(0,0,10,10)};var st=new StackPanel();st.Children.Add(Txt(pair[1]));var v=Txt("—",30);metrics[pair[0]]=v;st.Children.Add(v);b.Child=st;grid.Children.Add(b);}p.Children.Add(grid);gpuStatus=Txt("GPU 监测：等待采样");p.Children.Add(gpuStatus);applyStatus=Txt("配置：未应用");p.Children.Add(applyStatus);modelStatus=Txt("模型：尚未检查");p.Children.Add(modelStatus);permissionStatus=Txt("当前权限："+PermissionLabel()+"；全局输入不保证跨安全桌面。");p.Children.Add(permissionStatus);var row=new WrapPanel();row.Children.Add(Btn("打开模型目录",()=>OpenFolder(IOPath.Combine(root,"Models"))));row.Children.Add(Btn("打开日志目录",()=>OpenFolder(IOPath.Combine(host,"logs"))));p.Children.Add(row);p.Children.Add(Txt("提示：设备输出默认关闭，模型与参数预检可在不连接设备时进行。"));}
  TextBlock puzzleInfo,puzzleStatus,classHotkeyStatus;
  Canvas puzzleCanvas;PuzzleJson previewPuzzle;
  string PuzzleSnapshotPath{get{return IOPath.Combine(host,"trajectory_snapshot.txt");}}
  PuzzleJson ReadPuzzle(Dictionary<string,string> d){
   if(d["puzzle_mode"]=="stages")return PuzzleJson.FromStages(d["puzzle_stages"],double.Parse(d["v3_scale_y"],C));
   return PuzzleJson.Load(d["puzzle_json"],double.Parse(d["puzzle_rate"],C),double.Parse(d["puzzle_scale_x"],C),double.Parse(d["puzzle_scale_y"],C));
  }
  void PreviewPuzzle(){
   previewPuzzle=ReadPuzzle(Validated());puzzleInfo.Text="轨迹点："+previewPuzzle.Points.Count+" | 实际时间："+(previewPuzzle.DurationMs/1000).ToString("F3",C)+" 秒";
   DrawPuzzle();
  }
  void DrawPuzzle(){
   if(puzzleCanvas==null)return;puzzleCanvas.Children.Clear();if(previewPuzzle==null||puzzleCanvas.ActualWidth<30||puzzleCanvas.ActualHeight<30)return;
   var points=new List<Point>{new Point(0,0)};double x=0,y=0;
   foreach(var p in previewPuzzle.Points){x+=p.X*p.M*previewPuzzle.ScaleX;y+=p.Y*p.M*previewPuzzle.ScaleY;points.Add(new Point(x,y));}
   double minX=points.Min(p=>p.X),minY=points.Min(p=>p.Y),maxX=points.Max(p=>p.X),maxY=points.Max(p=>p.Y);
   double w=puzzleCanvas.ActualWidth,h=puzzleCanvas.ActualHeight;
   double factor=Math.Min((w-30)/Math.Max(1,maxX-minX),(h-30)/Math.Max(1,maxY-minY));
   var line=new Polyline{Stroke=Brushes.SeaGreen,StrokeThickness=2};
   foreach(var p in points)line.Points.Add(new Point(w/2+(p.X-(minX+maxX)/2)*factor,h/2+(p.Y-(minY+maxY)/2)*factor));
   puzzleCanvas.Children.Add(line);
   var dot=new Ellipse{Width=7,Height=7,Fill=Brushes.DarkBlue};Canvas.SetLeft(dot,line.Points[0].X-3.5);Canvas.SetTop(dot,line.Points[0].Y-3.5);puzzleCanvas.Children.Add(dot);
  }
  void BuildSettings(){
   var m=Page("采集 / 模型","采集与模型","选择模型、采集源和 ROI。模型文件与输入尺寸必须匹配。");
   var r=Page("资源 / 显示","性能与显示","正常会话使用轻量 PERF 日志，深度诊断请单独运行 Host 诊断批处理。");
   var x=Page("准星设置","准星设置","可选功能。未检测到准星时自动使用 ROI 中心，不会阻止目标选择。");
   var c=Page("控制 / 类别","控制与类别","每个数值旁的 − / + 按钮按最小实用单位调整；修改后点击保存 / 应用。");
   var d=Page("设备 / 快捷键","设备与快捷键","设备输出默认关闭。只有在你自己的离线测试环境中才需要启用。");
   var q=Page("轨迹解谜","轨迹解谜","左右键同时按住触发一次，任一键释放立即取消后续轨迹指令；ESC 中止。方向约定：dx>0 向右、dx<0 向左；dy>0 向下。");
   foreach(var group in Settings.Specs.GroupBy(s=>s.Group)){
    if(group.Key=="资源与显示"){
     var common=new Expander{Header="常用显示设置",IsExpanded=true,Margin=new Thickness(0,6,0,7)};
     var commonList=new StackPanel{Margin=new Thickness(4,5,0,0)};
     foreach(var spec in group.Where(s=>s.Key=="preview"||s.Key=="preview_fps"))commonList.Children.Add(Field(spec));
     common.Content=commonList;r.Children.Add(common);
     r.Children.Add(Txt("推荐：180 FPS 选项 + GPU 自动限频关闭 = 旧版不限速提交。显式较低上限与 Benchmark 仍然有效。"));
     var advanced=new Expander{Header="高级性能设置（一般不需要修改）",IsExpanded=false,Margin=new Thickness(0,6,0,7)};
     var advancedList=new StackPanel{Margin=new Thickness(4,5,0,0)};
     foreach(var spec in group.Where(s=>s.Key!="preview"&&s.Key!="preview_fps"))advancedList.Children.Add(Field(spec));
     advanced.Content=advancedList;r.Children.Add(advanced);
     continue;
    }
    StackPanel page=group.Key=="采集与模型"?m:group.Key=="准星设置"?x:group.Key=="设备与快捷键"?d:group.Key=="轨迹解谜"?q:c;
    var exp=new Expander{Header=group.Key,IsExpanded=!group.Key.StartsWith("类别 / ")||group.Key.Contains("BODY")||group.Key.Contains("HEAD"),Margin=new Thickness(0,6,0,7)};
    var list=new StackPanel{Margin=new Thickness(4,5,0,0)};
    foreach(var spec in group)list.Children.Add(Field(spec));
    exp.Content=list;page.Children.Add(exp);
   }
   c.Children.Add(Txt("V3.1.12：自动内置延迟 = 当前帧实际软件帧龄 + 手动下游延迟；手动模式固定总值。单步限幅仍按模型输入尺寸两倍设置。直连 V3 软件写入上限可选100Hz或1000Hz（保存后重启），不限制推理或轨迹线程；并非固定 HID 报告频率。无有效选中观测时停止新输出并取消待发送控制贡献；新增只读缺失诊断。"));
   classHotkeyStatus=Txt("类别状态：等待核心启动。启用设备输出后，类别快捷键仅切换该类别是否参与目标选择，不会卸载模型或停止 YOLO 推理。");
   c.Children.Add(classHotkeyStatus);
   var row=new WrapPanel();
   row.Children.Add(Btn("选择 ONNX / IR",()=>{var o=new OpenFileDialog{Filter="ONNX / IR 模型 (*.onnx;*.xml)|*.onnx;*.xml|ONNX (*.onnx)|*.onnx|OpenVINO IR (*.xml)|*.xml",CheckFileExists=true};if(o.ShowDialog()==true){((TextBox)edits["model"]).Text=o.FileName;_ = InspectModel();}}));
   row.Children.Add(Btn("检查模型",(Func<Task>)InspectModel));
   row.Children.Add(Btn("ONNX 一键转 IR",(Func<Task>)ConvertOnnxToIr));
   row.Children.Add(Btn("打开 INT8 校准工具",()=>{var path=IOPath.Combine(root,"Tools","Quantize-INT8.bat");if(!File.Exists(path))throw new FileNotFoundException("量化工具缺失");Process.Start(new ProcessStartInfo{FileName=path,UseShellExecute=true,WorkingDirectory=IOPath.GetDirectoryName(path)});}));
   m.Children.Add(row);m.Children.Add(Txt("采集方式：monitor / window 为 WGC；dxgi / gdi 为屏幕采集。切换后重启。GDI 轮询帧可能重复，建议关闭预览进行性能对比。"));m.Children.Add(Txt("模型输入支持 256 / 320 / 416 / 512 / 640。只检查结构，不代表模型精度或驱动兼容性已验证。"));
   var puzzleRow=new WrapPanel();
   puzzleRow.Children.Add(Btn("选择 JSON",()=>{var o=new OpenFileDialog{Filter="轨迹 JSON (*.json)|*.json",CheckFileExists=true};if(o.ShowDialog()==true){((ComboBox)edits["puzzle_mode"]).SelectedItem="json";((TextBox)edits["puzzle_json"]).Text=o.FileName;PreviewPuzzle();}}));
   puzzleRow.Children.Add(Btn("校验 / 预览轨迹",()=>PreviewPuzzle()));
   q.Children.Add(puzzleRow);
   q.Children.Add(Txt("多阶段模式：轨迹来源选 stages，在多阶段字段中填写速度,秒数，以分号分隔。可设0速度等待。速度为名义像素/秒，按当前 V3 Scale Y 转换计数；不使用 JSON 倍率或速率。保存后下次触发加载。"));
   puzzleInfo=Txt("尚未导入轨迹");q.Children.Add(puzzleInfo);
   puzzleCanvas=new Canvas{Height=250,Background=Brushes.White,ClipToBounds=true,Margin=new Thickness(0,4,0,8)};
   puzzleCanvas.SizeChanged+=(sender,args)=>DrawPuzzle();q.Children.Add(puzzleCanvas);
   puzzleStatus=Txt("运行状态：未启动");q.Children.Add(puzzleStatus);
   q.Children.Add(Txt("JSON、时间速率和 X/Y 倍率：运行中点击保存 / 应用后，在下一次左右键同时按下时加载。当前播放不被打断。只支持直连 MAKCU。PID 与轨迹采用均衡 1:1 轮询，作为独立移动命令交错发送，不再把反向位移相加抵消；最终净位移仍取决于两路命令的时序和方向。"));

  }
  FrameworkElement Field(Spec s){
   bool adjustable=s.Min.HasValue&&(s.Group=="控制参数"||s.Group.StartsWith("类别 / ")||s.Group=="轨迹解谜");
   var g=new Grid{Margin=new Thickness(0,3,0,3)};
   g.ColumnDefinitions.Add(new ColumnDefinition{Width=new GridLength(185)});
   g.ColumnDefinitions.Add(new ColumnDefinition{Width=new GridLength(1,GridUnitType.Star)});
   if(adjustable){g.ColumnDefinitions.Add(new ColumnDefinition{Width=new GridLength(38)});g.ColumnDefinitions.Add(new ColumnDefinition{Width=new GridLength(38)});}
   var l=Txt(s.Label+(s.Live?" · 实时":""));l.VerticalAlignment=VerticalAlignment.Center;g.Children.Add(l);
   Control e;
   if(s.Bool)e=new CheckBox{VerticalAlignment=VerticalAlignment.Center,MinHeight=32,Content="启用 / 关闭",Foreground=Brushes.Black,Background=Brushes.White};
   else if(s.Options!=null)e=new ComboBox{MinHeight=34,ItemsSource=s.Options};
   else if((s.Key.StartsWith("class",StringComparison.Ordinal)&&s.Key.EndsWith("_hotkey",StringComparison.Ordinal))||s.Key=="crosshair_sample_hotkey"){
    var hotkeyBox=new TextBox{MinHeight=34,VerticalContentAlignment=VerticalAlignment.Center,Padding=new Thickness(6,2,6,2),IsReadOnly=true,Background=Brushes.White,Tag="hotkey-capture"};
    hotkeyBox.ToolTip="点击此框后按下自定义按键或组合键；Esc / Backspace 清除。示例：F8、Ctrl+F8、Shift+4。";
    hotkeyBox.PreviewKeyDown+=(sender,args)=>CaptureHotkey(hotkeyBox,args);
    e=hotkeyBox;
   }else e=new TextBox{MinHeight=34,VerticalContentAlignment=VerticalAlignment.Center,Padding=new Thickness(6,2,6,2)};
   e.ToolTip=string.IsNullOrEmpty(s.Tip)?(s.Live?"运行中可应用":"下次启动生效"):s.Tip;e.AutomationPropertiesName(s.Label);Grid.SetColumn(e,1);g.Children.Add(e);
   if(adjustable&&e is TextBox box){
    double step=StepSize(s);
    var minus=new Button{Content="−",MinWidth=34,MinHeight=32,Padding=new Thickness(0),Margin=new Thickness(2,0,2,0),FontSize=17,ToolTip="每次减少 "+step.ToString("0.###",C)};
    minus.Click+=(sender,args)=>StepNumeric(box,s,-1);Grid.SetColumn(minus,2);g.Children.Add(minus);
    var plus=new Button{Content="+",MinWidth=34,MinHeight=32,Padding=new Thickness(0),Margin=new Thickness(2,0,2,0),FontSize=17,ToolTip="每次增加 "+step.ToString("0.###",C)};
    plus.Click+=(sender,args)=>StepNumeric(box,s,1);Grid.SetColumn(plus,3);g.Children.Add(plus);
   }
   edits.Add(s.Key,e);return g;
  }
  string ClassHotkeyKeyName(Key key){
   if(key>=Key.A&&key<=Key.Z)return key.ToString().ToUpperInvariant();
   if(key>=Key.D0&&key<=Key.D9)return ((int)key-(int)Key.D0).ToString(C);
   if(key>=Key.NumPad0&&key<=Key.NumPad9)return "NUMPAD"+((int)key-(int)Key.NumPad0).ToString(C);
   if(key>=Key.F1&&key<=Key.F12)return key.ToString().ToUpperInvariant();
   switch(key){
    case Key.Space:return "SPACE";case Key.Tab:return "TAB";case Key.Enter:return "ENTER";case Key.Back:return "BACKSPACE";
    case Key.Home:return "HOME";case Key.End:return "END";case Key.Insert:return "INSERT";case Key.Delete:return "DELETE";
    case Key.PageUp:return "PAGEUP";case Key.PageDown:return "PAGEDOWN";
    case Key.Left:return "LEFT";case Key.Right:return "RIGHT";case Key.Up:return "UP";case Key.Down:return "DOWN";
    default:return null;
   }
  }
  void CaptureHotkey(TextBox box,KeyEventArgs e){
   Key key=e.Key==Key.System?e.SystemKey:e.Key;
   if(key==Key.Escape||key==Key.Back){box.Text="";e.Handled=true;return;}
   if(key==Key.LeftCtrl||key==Key.RightCtrl||key==Key.LeftShift||key==Key.RightShift||key==Key.LeftAlt||key==Key.RightAlt){e.Handled=true;return;}
   string token=ClassHotkeyKeyName(key);if(token==null){e.Handled=true;return;}
   var parts=new List<string>();ModifierKeys mods=Keyboard.Modifiers;
   if((mods&ModifierKeys.Control)!=0)parts.Add("CTRL");
   if((mods&ModifierKeys.Shift)!=0)parts.Add("SHIFT");
   if((mods&ModifierKeys.Alt)!=0)parts.Add("ALT");
   parts.Add(token);box.Text=string.Join("+",parts);e.Handled=true;
  }
  double StepSize(Spec s){
   if(s.Int)return 1.0;
   if(s.Key.StartsWith("ki_")||s.Key.StartsWith("kd_"))return 0.001;
   switch(s.Key){
    case "deadzone":return 0.1;
    case "max_target_speed":return 10.0;
    case "max_move":case "derivative_filter_ms":case "latency_comp_ms":case "max_prediction_ms":case "max_lead_px":return 1.0;
    case "smooth":case "confidence":case "velocity_alpha":return 0.01;
    default:return 0.01;
   }
  }
  void StepNumeric(TextBox box,Spec s,int direction){
   double value;
   if(!double.TryParse(box.Text,NumberStyles.Float,C,out value)||double.IsNaN(value)||double.IsInfinity(value))value=double.Parse(s.Default,C);
   value=Math.Max(s.Min.Value,Math.Min(s.Max.Value,value+direction*StepSize(s)));
   box.Text=s.Int?Math.Round(value).ToString("0",C):value.ToString("0.###",C);
   box.CaretIndex=box.Text.Length;
  }
  void BuildProfiles(){var p=Page("配置管理","配置管理","保存、复制、导入、导出和恢复，更新时不需要重新填写每一项。");profileList=new ComboBox{MinHeight=36,Margin=new Thickness(0,8,0,8)};p.Children.Add(profileList);var row=new WrapPanel();row.Children.Add(Btn("载入所选方案",()=>{if(profileList.SelectedItem==null)throw new Exception("请先选择配置");LoadProfile((string)profileList.SelectedItem);}));row.Children.Add(Btn("另存新方案",()=>{var sd=new SaveFileDialog{InitialDirectory=profiles,Filter="配置 (*.json)|*.json",FileName="方案.json",AddExtension=true};if(sd.ShowDialog()==true){Settings.Save(sd.FileName,Validated());RefreshProfiles();profileStatus.Text="已保存："+sd.FileName;}}));row.Children.Add(Btn("导入 JSON",()=>{var o=new OpenFileDialog{Filter="配置 (*.json)|*.json"};if(o.ShowDialog()==true)LoadProfile(o.FileName);}));row.Children.Add(Btn("导出 JSON",()=>{var sd=new SaveFileDialog{Filter="配置 (*.json)|*.json",FileName="CSAssist-profile.json"};if(sd.ShowDialog()==true)Settings.Save(sd.FileName,Validated());}));p.Children.Add(row);var row2=new WrapPanel();row2.Children.Add(Btn("恢复默认（未应用）",()=>{LoadEdits(Settings.Defaults(host));profileStatus.Text="已恢复默认，点击保存 / 应用才生效。";}));row2.Children.Add(Btn("撤回上一次保存",()=>{LoadEdits(previousSaved);profileStatus.Text="已恢复上一次保存前的值，点击应用确认。";}));row2.Children.Add(Btn("打开配置目录",()=>OpenFolder(profiles)));row2.Children.Add(Btn("检查配置差异",()=>{var now=ReadEdits();var dif=Settings.Specs.Where(s=>now[s.Key]!=lastSaved[s.Key]).Select(s=>s.Label+"："+lastSaved[s.Key]+" → "+now[s.Key]);profileStatus.Text=string.Join("\n",dif.DefaultIfEmpty("没有未保存的修改"));}));p.Children.Add(row2);profileStatus=Txt("配置文件："+config);p.Children.Add(profileStatus);}
  void BuildCalibration(){
   var p=Page("测试 / 校准","一键性能测试与使用指南","普通使用不需要手动整定 PID。这里主要用于检查推理速度并自动保存报告。");
   p.Children.Add(Txt("普通用户只需三步：\n1. 确认“设备 / 快捷键”中的设备输出保持关闭。\n2. 点击“启动只读推理”，等待运行总览显示推理 FPS。\n3. 点击“开始测量”，等待测量结束；报告会自动保存在 Measurements 文件夹。"));
   studyDuration=new ComboBox{ItemsSource=new[]{30,60},SelectedIndex=0,Width=120,HorizontalAlignment=HorizontalAlignment.Left,MinHeight=32};
   p.Children.Add(Txt("测量时长（秒，默认 30 秒，另加 5 秒预热）"));p.Children.Add(studyDuration);
   var quick=new WrapPanel();
   quick.Children.Add(Btn("① 启动只读推理",(Func<Task>)StartReadOnly));
   quick.Children.Add(Btn("② 开始测量",StartStudy));
   quick.Children.Add(Btn("取消测量",()=>AbortStudy("用户取消")));
   quick.Children.Add(Btn("打开报告文件夹",()=>OpenFolder(IOPath.Combine(root,"Measurements"))));
   p.Children.Add(quick);
   studyStatus=Txt("未测量");p.Children.Add(studyStatus);
   studyDetails=Txt("测量只反映软件帧率和帧龄，不等于真实鼠标或设备响应延迟。");p.Children.Add(studyDetails);
   var advanced=new Expander{Header="高级功能（普通使用不需要）",IsExpanded=false,Margin=new Thickness(0,10,0,7)};
   var more=new StackPanel{Margin=new Thickness(4,5,0,0)};
   benchmarkLimit=new ComboBox{ItemsSource=new[]{60,120,180},SelectedIndex=2,Width=120,HorizontalAlignment=HorizontalAlignment.Left,MinHeight=32};
   more.Children.Add(Txt("固定帧率 Benchmark：用于对比不同帧率上限，不是日常运行模式。"));more.Children.Add(benchmarkLimit);
   more.Children.Add(Btn("启动只读 Benchmark",(Func<Task>)(()=>StartCore((int)benchmarkLimit.SelectedItem))));
   more.Children.Add(Btn("导出测量报告",ExportStudy));
   more.Children.Add(Btn("OpenVINO 离线异步验证",(Func<Task>)RunOfflineAsyncLab));
   more.Children.Add(Txt("离线模拟校准需要独立台架 CSV。它不会读取游戏画面，也不能代替真实设备测试；没有台架数据时请不要使用。"));
   more.Children.Add(Btn("打开离线模拟校准实验室（高级）",()=>{if(Running()||starting||stopping)throw new InvalidOperationException("请先停止推理");var d=Validated();var usable=measured!=null&&measured.Valid&&measured.Benchmark==0&&PerformanceStudy.Same(measured.Config,d)?measured:null;var w=new CalibrationWindow(d,profiles,usable){Owner=this};if(w.ShowDialog()==true&&w.Draft!=null){if(Running()||starting||stopping)throw new InvalidOperationException("核心未停止");LoadEdits(w.Draft);applyStatus.Text="已载入离线建议，尚未保存；设备输出关闭";status.Text=applyStatus.Text;}RefreshProfiles();}));
   advanced.Content=more;p.Children.Add(advanced);
  }
  async Task RunOfflineAsyncLab(){
   if(Running()||starting||stopping||closing)throw new InvalidOperationException("请先停止正常推理。");
   var exe=IOPath.Combine(host,"OpenVinoAsyncLab.exe");
   if(!File.Exists(exe))throw new FileNotFoundException("缺少离线验证工具");
   var pick=new OpenFileDialog{Title="选择离线验证模型（不采集屏幕，不输出设备指令）",Filter="ONNX / IR 模型 (*.onnx;*.xml)|*.onnx;*.xml",CheckFileExists=true};
   if(pick.ShowDialog()!=true)return;
   var dialog=new Window{Title="OpenVINO 离线异步验证",Owner=this,WindowStartupLocation=WindowStartupLocation.CenterOwner,SizeToContent=SizeToContent.Height,Width=480,ResizeMode=ResizeMode.NoResize};
   var panel=new StackPanel{Margin=new Thickness(20)};
   panel.Children.Add(new TextBlock{Text="仅使用程序生成的离线张量；不启动采集或设备输出。结果仅用于通用模型验证。",TextWrapping=TextWrapping.Wrap});
   var device=new ComboBox{ItemsSource=new[]{"CPU","GPU","GPU.0"},SelectedIndex=0,Margin=new Thickness(0,6,0,12)};
   var hint=new ComboBox{ItemsSource=new[]{"latency","throughput"},SelectedIndex=0,Margin=new Thickness(0,6,0,12)};
   var requests=new ComboBox{ItemsSource=new[]{"1","2","4","8","16","auto"},SelectedIndex=0,Margin=new Thickness(0,6,0,12)};
   var jobs=new ComboBox{ItemsSource=new[]{"32","100","200","500"},SelectedIndex=1,Margin=new Thickness(0,6,0,12)};
   foreach(var item in new[]{new{Label="执行设备",Box=device},new{Label="性能提示",Box=hint},new{Label="离线请求数",Box=requests},new{Label="测量样本数",Box=jobs}}){panel.Children.Add(new TextBlock{Text=item.Label});panel.Children.Add(item.Box);}
   var ok=new Button{Content="运行离线验证",IsDefault=true,MinHeight=36};ok.Click+=(s,e)=>dialog.DialogResult=true;panel.Children.Add(ok);dialog.Content=panel;
   if(dialog.ShowDialog()!=true)return;
   var args=new[]{pick.FileName,(string)device.SelectedItem,(string)hint.SelectedItem,(string)requests.SelectedItem,(string)jobs.SelectedItem};
   starting=true;tabs.IsEnabled=false;startButton.IsEnabled=false;status.Text="离线异步验证中…";
   try{
    var report=await Task.Run(()=>{
     var psi=new ProcessStartInfo{FileName=exe,Arguments=string.Join(" ",args.Select(Quote)),WorkingDirectory=host,UseShellExecute=false,CreateNoWindow=true,RedirectStandardOutput=true,RedirectStandardError=true};
     using(var process=Process.Start(psi)){
      var stdout=process.StandardOutput.ReadToEndAsync();var stderr=process.StandardError.ReadToEndAsync();
      if(!process.WaitForExit(300000)){process.Kill();process.WaitForExit();throw new TimeoutException("离线验证超时。");}
      Task.WaitAll(stdout,stderr);
      if(process.ExitCode!=0)throw new InvalidOperationException("离线验证失败："+stderr.Result);
      if(!stdout.Result.Contains("validated=1"))throw new InvalidDataException("未收到验证成功标记");
      var folder=IOPath.Combine(root,"Measurements");Directory.CreateDirectory(folder);
      var file=IOPath.Combine(folder,"offline-async-"+DateTime.Now.ToString("yyyyMMdd-HHmmss-fff")+".txt");
      File.WriteAllText(file,stdout.Result+Environment.NewLine+stderr.Result,new UTF8Encoding(true));
      return file;
     }
    });
    status.Text="离线验证完成："+report;
    if(!closing)MessageBox.Show("离线报告已保存："+Environment.NewLine+report,"OpenVINO",MessageBoxButton.OK,MessageBoxImage.Information);
   }finally{starting=false;tabs.IsEnabled=true;UpdateButtons();}
  }
  Task StartReadOnly(){
   if(Running()||starting||stopping)throw new InvalidOperationException("请先停止当前推理，再启动只读测试。");
   if(Validated()["assist_enabled"]!="false")throw new InvalidOperationException("请先在“设备 / 快捷键”中关闭设备输出，再启动只读测试。");
   return StartCore(0);
  }
  void StartStudy(){
   if(study!=null)throw new InvalidOperationException("已有测量正在进行");
   if(!Running()||starting||stopping||pendingRevision!=0||startedSettings==null||history.Count==0)throw new InvalidOperationException("请等待只读推理启动且配置确认");
   if(startedSettings["assist_enabled"]!="false"||lastSaved["assist_enabled"]!="false"||history.Last().Get("AssistConfigured")!="0")throw new InvalidOperationException("请关闭设备输出后重启只读推理");
   if(!PerformanceStudy.Same(Validated(),lastSaved)||Settings.Specs.Any(s=>!s.Live&&startedSettings[s.Key]!=lastSaved[s.Key]))throw new InvalidOperationException("配置尚未应用或有启动项需要重启");
   if(history.Last().Number("ConfigRevision")!=revision)throw new InvalidOperationException("核心未确认当前配置版本，请重新应用或重启");
   double tick=history.Last().Number("PerfTickMs");ulong now=GetTickCount64();if(double.IsNaN(tick)||tick>now||now-tick>3000)throw new InvalidOperationException("核心统计过期或版本不匹配");
   measured=null;study=new PerformanceStudy(now,(int)studyDuration.SelectedItem,lastSaved,revision,sessionBenchmark);studyStatus.Text="预热 5 秒";studyDetails.Text="采样时请保持配置不变；零帧窗口计入质量评估。";
  }
  void AbortStudy(string reason){if(study==null)return;study=null;studyStatus.Text="测量已取消："+reason;studyDetails.Text="未生成有效测量，不改变任何配置。";}
  void UpdateStudy(){if(study==null)return;ulong now=GetTickCount64();if(now<study.Begin){studyStatus.Text="预热："+Math.Ceiling((study.Begin-now)/1000.0)+" 秒";return;}if(now<study.End+1500){studyStatus.Text=now<study.End?"测量剩余："+Math.Ceiling((study.End-now)/1000.0)+" 秒":"正在汇总";return;}measured=study.Complete();study=null;studyStatus.Text=measured.Reason;studyDetails.Text=measured.Text.Split(new[]{"原始窗口 CSV"},StringSplitOptions.None)[0];try{string path=IOPath.Combine(root,"Measurements","measurement-"+DateTime.Now.ToString("yyyyMMdd-HHmmss-fff")+".txt");Settings.Atomic(path,measured.Text);studyStatus.Text+="；报告已自动保存";}catch(Exception ex){studyStatus.Text+="；报告保存失败："+ex.Message;}}
  void ExportStudy(){if(measured==null)throw new InvalidOperationException("没有已完成测量");var s=new SaveFileDialog{Filter="测量报告 (*.txt)|*.txt",FileName="measurement-"+DateTime.Now.ToString("yyyyMMdd-HHmmss")+".txt"};if(s.ShowDialog()==true)File.WriteAllText(s.FileName,measured.Text,new UTF8Encoding(true));}
  void BuildPerformance(){var p=Page("性能 / 日志","性能监控","最新 60 个采样点；核心逐秒输出统计。GPU 性能计数器不可用时显示未知。");graph=new Canvas{Height=190,Background=new SolidColorBrush(Color.FromRgb(24,33,47)),ClipToBounds=true,Margin=new Thickness(0,5,0,10)};graph.SizeChanged+=(s,e)=>DrawGraph();p.Children.Add(graph);p.Children.Add(Txt("蓝：采集 FPS   绿：推理 FPS   纵轴自动缩放"));perfDetails=Txt("等待推理启动");p.Children.Add(perfDetails);var row=new WrapPanel();row.Children.Add(Btn("采样 30 秒",()=>{if(!Running())throw new Exception("请先启动推理");sample.Clear();sampleUntil=DateTime.Now.AddSeconds(30);sampleStatus.Text="采样中";}));row.Children.Add(Btn("导出 CSV",()=>Export()));row.Children.Add(Btn("复制诊断日志",()=>Clipboard.SetText(string.Join(Environment.NewLine,logLines))));p.Children.Add(row);sampleStatus=Txt("未采样");p.Children.Add(sampleStatus);logBox=new TextBox{IsReadOnly=true,AcceptsReturn=true,TextWrapping=TextWrapping.NoWrap,HorizontalScrollBarVisibility=ScrollBarVisibility.Auto,VerticalScrollBarVisibility=ScrollBarVisibility.Auto,Height=230,FontFamily=new FontFamily("Consolas"),FontSize=12};p.Children.Add(logBox);}
  void BuildAccessibilityPractice(){var p=Page("无障碍练习","离线辅助点击练习","区域随练习图形尺寸自动变化；保留单击、长按、触发等待、冷却、右键强制授权。");p.Children.Add(Txt("练习目标由本程序绘制，事件只改变练习窗口内的状态和计数；不连接推理结果、不向其他窗口或设备发送鼠标事件。"));p.Children.Add(Btn("打开练习窗口",()=>{if(Running()||starting||stopping)throw new InvalidOperationException("请先停止主程序推理，再进行独立练习");var w=new AccessibilityPracticeWindow{Owner=this};w.ShowDialog();}));}
  void BuildHelp(){var p=Page("帮助","使用说明","产品化版本：日常设置已简化，数值可用 − / + 微调；准星未识别时自动回退 ROI 中心。");p.Children.Add(Txt("1. 在采集 / 模型页选择自己的 ONNX 或量化后的 IR XML。\n2. 检查模型形状与输入尺寸，选择推理后端。\n3. 点击启动推理。\n4. 实时参数修改后点击保存 / 应用，确认核心 ACK。\n5. 性能页采样并导出 CSV。\n6. 停止推理会先请求正常退出，超过等待期限才强制终止。\n\n默认 180 FPS 选项表示旧版不限速提交，自动 GPU 限频默认关闭；OpenVINO 默认使用同步推理和 MEDIUM / MEDIUM 队列提示。准星识别关闭时不执行扫描。"));p.Children.Add(Btn("打开本地帮助",()=>{var path=IOPath.Combine(root,"V5.0.3-Guide.md");if(File.Exists(path))Process.Start(new ProcessStartInfo{FileName=path,UseShellExecute=true});else throw new Exception("帮助文件未找到");}));}
  void LoadEdits(Dictionary<string,string>d){foreach(var s in Settings.Specs){string v=d[s.Key];if(edits[s.Key] is CheckBox ck)ck.IsChecked=v=="true";else if(edits[s.Key] is ComboBox cb)cb.SelectedItem=v;else ((TextBox)edits[s.Key]).Text=v;}((CheckBox)edits["assist_enabled"]).IsChecked=false;((CheckBox)edits["puzzle_enabled"]).IsChecked=false;}
  Dictionary<string,string> ReadEdits(){var d=new Dictionary<string,string>();foreach(var s in Settings.Specs){Control e=edits[s.Key];d[s.Key]=e is CheckBox ck?(ck.IsChecked==true?"true":"false"):e is ComboBox cb?(cb.SelectedItem as string??""):((TextBox)e).Text.Trim();}return d;}
  Dictionary<string,string> Validated(){var d=ReadEdits();string err=Settings.Validate(d);if(err!=null)throw new InvalidDataException(err);return d;}
  void RefreshProfiles(){profileList.ItemsSource=Directory.GetFiles(profiles,"*.json").OrderBy(x=>x).ToArray();if(profileList.Items.Count>0)profileList.SelectedIndex=0;}
  void LoadProfile(string path){var d=Settings.Read(path,host);var err=Settings.Validate(d);if(err!=null)throw new InvalidDataException(err);LoadEdits(d);profileStatus.Text="已载入："+path+"（未应用）";}
  bool Running(){try{return child!=null&&!child.HasExited;}catch(InvalidOperationException){return false;}}
  void Apply(){if(Running()&&sessionBenchmark>0)throw new InvalidOperationException("请停止 Benchmark 后修改配置");if(starting)throw new InvalidOperationException("正在启动，请在启动后应用参数");if(configRecoveryRequired&&MessageBox.Show("保存将替换损坏的配置，原文件将备份至 Profiles。确认保存？","配置恢复",MessageBoxButton.YesNo)!=MessageBoxResult.Yes)return;ApplySnapshot(Validated());}
  void ApplySnapshot(Dictionary<string,string> d){
   if(Running()&&sessionBenchmark>0)throw new InvalidOperationException("请停止 Benchmark 后修改配置");
   AbortStudy("配置已应用");
   bool running=Running();
   bool updatePuzzle=d["puzzle_enabled"]=="true"&&(!running||(startedSettings!=null&&startedSettings["puzzle_enabled"]=="true"));
   PuzzleJson preparedPuzzle=updatePuzzle?ReadPuzzle(d):null;
   int nextRevision=revision>=int.MaxValue-1?1:revision+1;
   if(File.Exists(config)){string backup=IOPath.Combine(profiles,"LastSaved.backup");File.Copy(config,backup,true);}
   Settings.SavePair(config,ini,d,nextRevision,preparedPuzzle!=null?PuzzleSnapshotPath:null,preparedPuzzle!=null?preparedPuzzle.Snapshot(nextRevision):null);
   revision=nextRevision;configRecoveryRequired=false;
   previousSaved=lastSaved;lastSaved=new Dictionary<string,string>(d);
   if(running){
    pendingRevision=revision;pendingAt=DateTime.Now;
    bool restart=startedSettings!=null&&Settings.Specs.Any(s=>!s.Live&&d[s.Key]!=startedSettings[s.Key]);
    applyStatus.Text="已写入，等待核心确认 #"+revision+(updatePuzzle?"；轨迹快照 #"+revision+"，下一次双键触发加载":"")+(restart?"；另有启动项需重启":"");
   }else applyStatus.Text="已保存，下次启动生效";
  }
  async Task ConvertOnnxToIr(){
   if(Running()||starting||stopping||closing)throw new InvalidOperationException("请先停止推理，再转换模型。");
   var source=IOPath.GetFullPath(((TextBox)edits["model"]).Text);
   if(!File.Exists(source)||!IOPath.GetExtension(source).Equals(".onnx",StringComparison.OrdinalIgnoreCase))throw new InvalidDataException("请先选择一个 ONNX 模型。");
   var original=ModelInfo.Read(source);
   var exe=IOPath.Combine(host,"OpenVinoIRConverter.exe");
   if(!File.Exists(exe))throw new FileNotFoundException("缺少 OpenVinoIRConverter.exe");
   var dialog=new Window{Title="ONNX 一键转换为 IR",Owner=this,WindowStartupLocation=WindowStartupLocation.CenterOwner,SizeToContent=SizeToContent.Height,Width=480,ResizeMode=ResizeMode.NoResize};
   var panel=new StackPanel{Margin=new Thickness(20)};
   panel.Children.Add(new TextBlock{Text="权重保存方式（不等同于推理输出精度）",TextWrapping=TextWrapping.Wrap});
   var weight=new ComboBox{ItemsSource=new[]{"FP32（不额外压缩）","FP16（压缩权重）"},SelectedIndex=0,Margin=new Thickness(0,6,0,12)};
   panel.Children.Add(weight);
   panel.Children.Add(new TextBlock{Text="IR 输出张量精度"});
   var output=new ComboBox{ItemsSource=new[]{"保留原模型输出精度","FP32","FP16"},SelectedIndex=0,Margin=new Thickness(0,6,0,12)};
   panel.Children.Add(output);
   panel.Children.Add(new TextBlock{Text="转换将在原 ONNX 旁创建新文件夹；不覆盖原模型或已有 IR。",TextWrapping=TextWrapping.Wrap});
   var ok=new Button{Content="开始转换",IsDefault=true,Margin=new Thickness(0,14,0,0),MinHeight=34};
   ok.Click+=(s,e)=>dialog.DialogResult=true;panel.Children.Add(ok);dialog.Content=panel;
   if(dialog.ShowDialog()!=true)return;
   string mode=weight.SelectedIndex==1?"fp16":"fp32",outMode=output.SelectedIndex==1?"fp32":output.SelectedIndex==2?"fp16":"preserve";
   string stem=IOPath.GetFileNameWithoutExtension(source);
   string dest=IOPath.Combine(IOPath.GetDirectoryName(source),stem+"_ir_"+mode+"_"+outMode);
   if(Directory.Exists(dest)||File.Exists(dest))throw new IOException("输出目录已存在，请移动或重命名该目录后重试："+dest);
   string xml=IOPath.Combine(dest,stem+".xml");
   starting=true;tabs.IsEnabled=false;startButton.IsEnabled=false;
   modelStatus.Text="正在转换 ONNX → IR…";status.Text=modelStatus.Text;
   try{
    await Task.Run(()=>{
     var psi=new ProcessStartInfo{FileName=exe,Arguments=string.Join(" ",new[]{source,dest,mode,outMode}.Select(Quote)),WorkingDirectory=host,UseShellExecute=false,CreateNoWindow=true,RedirectStandardOutput=true,RedirectStandardError=true};
     using(var p=Process.Start(psi)){
      var stdout=p.StandardOutput.ReadToEndAsync();var stderr=p.StandardError.ReadToEndAsync();
      if(!p.WaitForExit(300000)){p.Kill();p.WaitForExit();throw new TimeoutException("转换超过 5 分钟，已停止。");}
      Task.WaitAll(stdout,stderr);
      if(p.ExitCode!=0)throw new InvalidOperationException("IR 转换失败："+stderr.Result);
     }
     var result=ModelInfo.Read(xml);
     if(result.Size!=original.Size||result.Rows!=original.Rows)throw new InvalidDataException("转换后的模型尺寸或输出行数不一致。");
    });
    if(closing)return;
    ((TextBox)edits["model"]).Text=xml;
    ((ComboBox)edits["backend"]).SelectedItem="openvino";
    await InspectModel();
    status.Text="IR 转换成功，已选择新模型；请保存 / 应用。";
    MessageBox.Show("转换成功："+Environment.NewLine+xml,"ONNX → IR",MessageBoxButton.OK,MessageBoxImage.Information);
   }finally{starting=false;tabs.IsEnabled=true;UpdateButtons();}
  }
  async Task InspectModel(){int ticket=++inspectionGeneration;string p=((TextBox)edits["model"]).Text;modelStatus.Text="模型检查中…";try{var m=await Task.Run(()=>ModelInfo.Read(p));if(ticket!=inspectionGeneration||p!=((TextBox)edits["model"]).Text)return;((ComboBox)edits["model_size"]).SelectedItem=m.Size.ToString(C);modelStatus.Text="模型："+m.Size+" × "+m.Size+" | 输出 "+m.Rows+" × 6 "+m.OutputPrecision+" | "+(m.Bytes/1048576.0).ToString("F1",C)+" MB；结构检查通过"+(m.Quantized?" | 检测到 8-bit FakeQuantize":"");status.Text=modelStatus.Text;}catch(Exception e){if(ticket!=inspectionGeneration||p!=((TextBox)edits["model"]).Text)return;Program.LogException(host,e,"InspectModel");modelStatus.Text="模型预检失败："+e.Message;status.Text=modelStatus.Text;}}
  void ResetSessionUi(){
   if(studyStatus==null||studyDetails==null||logBox==null||perfDetails==null||sampleStatus==null||graph==null)
    throw new InvalidOperationException("启动界面初始化不完整（测量或日志控件缺失）");
   history.Clear();sample.Clear();sampleUntil=null;measured=null;studyStatus.Text="新会话，未测量";studyDetails.Text="请在只读运行时测量";logLines.Clear();logBox.Clear();DrawGraph();foreach(var metric in metrics.Values)metric.Text="—";perfDetails.Text="等待新会话统计";sampleStatus.Text="未采样";
  }
  internal static void StartupUiSelfTest(){
   var testRoot=IOPath.Combine(IOPath.GetTempPath(),"CSAssist-Startup-"+Guid.NewGuid().ToString("N"));
   Directory.CreateDirectory(testRoot);
   var app=new Application{ShutdownMode=ShutdownMode.OnExplicitShutdown};
   MainWindow w=null;
   try{
    w=new MainWindow(testRoot);
    var practice=new AccessibilityPracticeWindow();practice.Close();
    if(w.studyStatus==null||w.studyDetails==null||w.studyDuration==null||w.benchmarkLimit==null)
     throw new Exception("Startup UI regression: calibration controls missing");
    w.ResetSessionUi();
    if(w.studyStatus.Text!="新会话，未测量"||w.studyDetails.Text!="请在只读运行时测量")
     throw new Exception("Startup UI regression: session reset failed");
    w.ResetSessionUi();
   }finally{
    if(w!=null){w.timer.Stop();w.Close();}
    app.Shutdown();
    try{Directory.Delete(testRoot,true);}catch(IOException){}
   }
  }
  Task Start(){return StartCore(0);}
  async Task StartCore(int benchmark){if(Running()||stopping||starting||closing)return;if(child!=null)Finish();starting=true;startButton.IsEnabled=false;tabs.IsEnabled=false;++inspectionGeneration;try{if(configRecoveryRequired)throw new InvalidOperationException("原配置无效，请先检查参数并点击保存 / 应用");var d=Validated();if(benchmark>0&&d["assist_enabled"]!="false")throw new InvalidOperationException("Benchmark 前必须关闭设备输出");if(d["puzzle_enabled"]=="true"&&(benchmark>0||d["assist_enabled"]!="true"||d["output_mode"]!="makcu"||string.IsNullOrWhiteSpace(d["puzzle_process"])))throw new InvalidOperationException("轨迹解谜需要启用直连 MAKCU，并指定前台进程；Benchmark 不支持。");if(d["physical_motion_mask"]=="true"&&(benchmark>0||d["assist_enabled"]!="true"||d["output_mode"]!="makcu"))throw new InvalidOperationException("实体位移屏蔽需要正常会话、设备输出及直连 MAKCU");sessionBenchmark=benchmark;string exe=IOPath.Combine(host,"WGCMonitorROI.exe");if(!File.Exists(exe))throw new FileNotFoundException("缺少 Host/WGCMonitorROI.exe");status.Text="正在检查模型…";var mi=await Task.Run(()=>ModelInfo.Read(d["model"]));if(d["ov_int8"]=="true"&&IOPath.GetExtension(d["model"]).Equals(".xml",StringComparison.OrdinalIgnoreCase)&&!mi.Quantized)throw new InvalidDataException("IR 中未检测到 8-bit FakeQuantize；请先完成 INT8 校准");if(mi.Size.ToString(C)!=d["model_size"])throw new InvalidDataException("模型尺寸不匹配，请点击检查模型");if(d["assist_enabled"]=="true"&&MessageBox.Show("确认只在自行控制的离线环境使用设备输出？","确认输出",MessageBoxButton.YesNo)!=MessageBoxResult.Yes)return;ApplySnapshot(d);startedSettings=new Dictionary<string,string>(d);ResetSessionUi();int generation=Interlocked.Increment(ref sessionGeneration);ClearMessages();string evt="Local\\CSAssist.Stop."+Guid.NewGuid().ToString("N");stopEvent=new EventWaitHandle(false,EventResetMode.ManualReset,evt);var a=new List<string>();Action<string,string> add=(k,v)=>{a.Add(k);a.Add(v);};foreach(var kv in new[]{new[]{"--capture","capture"},new[]{"--roi","roi"},new[]{"--model","model"},new[]{"--model-size","model_size"},new[]{"--backend","backend"},new[]{"--ov-requests","requests"},new[]{"--ov-queue-priority","ov_queue_priority"},new[]{"--ov-queue-throttle","ov_queue_throttle"},new[]{"--wgc-buffers","buffers"},new[]{"--wgc-min-interval-ms","wgc_min_interval"},new[]{"--ov-input","ov_input"}})add(kv[0],d[kv[1]]);if(d["ov_readonly_async"]=="true"){a.Add("--ov-readonly-async");add("--ov-performance-hint",d["ov_performance_hint"]);}if(d["backend"]=="openvino"&&(d["ov_async"]=="true"||d["ov_remote"]=="true"||d["ov_readonly_async"]=="true")){a.Add("--ov-async");add("--async-wake",d["async_wake"]);add("--async-priority",d["async_priority"]);}if(d["ov_remote"]=="true"){a.Add("--ov-remote");add("--gpu-sync",d["gpu_sync"]);add("--remote-execution",d["ov_readonly_async"]=="true"?"callback":d["remote_execution"]);if(d["gpu_persistent_binding"]=="true")a.Add("--gpu-persistent-binding");}if(d["capture"]=="dxgi")add("--dxgi-api",d["dxgi_api"]);if(d["gpu_state_reuse"]!="true")a.Add("--legacy-gpu-state");if(d["gpu_timestamp_profile"]=="true")a.Add("--gpu-timestamp-profile");if(d["ov_op_profile"]=="true")a.Add("--ov-op-profile");if(d["ov_int8"]=="true")a.Add("--ov-int8");add("--dispatch","event");if(benchmark>0)add("--benchmark-fps",benchmark.ToString(C));add("--stop-event",evt);add("--parent-pid",Process.GetCurrentProcess().Id.ToString(C));if(d["capture"]=="window"){add("--window-process",d["window_process"]);if(d["window_title"]!="")add("--window-title",d["window_title"]);}add("--preview-fps",d["preview_fps"]);if(d["preview"]!="true")a.Add("--no-preview");if(d["crosshair_enabled"]=="true")a.Add("--crosshair-enable");if(d["assist_enabled"]=="true"){a.Add("--assist-arm");add("--assist-hotkey",d["hotkey"]);add("--assist-hotkey-mode",d["hotkey_mode"]);add("--output-mode",d["output_mode"]);if(d["output_mode"]=="udp"){System.Net.IPAddress ip;if(!System.Net.IPAddress.TryParse(d["receiver_ip"],out ip)||ip.AddressFamily!=System.Net.Sockets.AddressFamily.InterNetwork)throw new Exception("IPv4 无效");add("--udp-ip",d["receiver_ip"]);add("--udp-port",d["port"]);}else{if(!System.Text.RegularExpressions.Regex.IsMatch(d["makcu_port"],@"^COM[1-9][0-9]*$",System.Text.RegularExpressions.RegexOptions.IgnoreCase))throw new Exception("COM 端口无效");add("--makcu-port",d["makcu_port"]);add("--makcu-baud",d["makcu_baud"]);add("--makcu-pid-rate-hz",d["makcu_pid_rate_hz"]);if(d["physical_motion_mask"]=="true")a.Add("--physical-motion-mask");}}
   if(d["puzzle_enabled"]=="true"){add("--trajectory-snapshot",PuzzleSnapshotPath);add("--trajectory-process",d["puzzle_process"].Trim());}
   child=new Process{StartInfo=new ProcessStartInfo{FileName=exe,Arguments=string.Join(" ",a.Select(Quote)),WorkingDirectory=host,UseShellExecute=false,CreateNoWindow=true,RedirectStandardOutput=true,RedirectStandardError=true,StandardOutputEncoding=Encoding.UTF8,StandardErrorEncoding=Encoding.UTF8}};child.OutputDataReceived+=(s,e)=>Enqueue(e.Data,generation);child.ErrorDataReceived+=(s,e)=>Enqueue(e.Data,generation);child.Start();child.BeginOutputReadLine();child.BeginErrorReadLine();status.Text="核心启动中：加载 / 编译 / 预热";pendingRevision=revision;pendingAt=DateTime.Now;applyStatus.Text="等待核心确认 #"+revision;}
   catch(Exception e){if(child!=null&&!Running()){child.Dispose();child=null;}if(!Running()&&stopEvent!=null){stopEvent.Dispose();stopEvent=null;}Error(e);}finally{starting=false;tabs.IsEnabled=true;UpdateButtons();}}
  static string Quote(string s){if(s.IndexOf('\"')>=0)throw new ArgumentException("参数包含双引号");return "\""+s+(s.EndsWith("\\")?"\\":"")+"\"";}
  void Enqueue(string s,int generation){if(s==null||generation!=Volatile.Read(ref sessionGeneration))return;if(Interlocked.Increment(ref queuedMessages)>2048){Interlocked.Decrement(ref queuedMessages);Interlocked.Increment(ref droppedMessages);return;}messages.Enqueue(Tuple.Create(generation,s));}
  void ClearMessages(){Tuple<int,string> ignored;while(messages.TryDequeue(out ignored))Interlocked.Decrement(ref queuedMessages);}
  void Stop(){AbortStudy("推理停止");if(!Running()){UpdateButtons();return;}if(stopping)return;stopping=true;stopAt=DateTime.Now;status.Text="正在正常停止…";if(stopEvent!=null)stopEvent.Set();UpdateButtons();}
  void Finish(){AbortStudy("核心退出");int code=child.ExitCode;Interlocked.Increment(ref sessionGeneration);ClearMessages();child.Dispose();child=null;if(stopEvent!=null){stopEvent.Dispose();stopEvent=null;}status.Text=stopping?"已停止（退出码 "+code+"）":"核心已退出（退出码 "+code+"）";stopping=false;pendingRevision=0;sessionBenchmark=0;sampleUntil=null;sampleStatus.Text="会话结束，保留 "+sample.Count+" 个采样点";foreach(var metric in metrics.Values)metric.Text="—";applyStatus.Text="核心已退出";UpdateButtons();if(closing)Dispatcher.BeginInvoke(new Action(Close));}
  void UpdateButtons(){bool run=Running();startButton.IsEnabled=!run&&!stopping&&!starting;stopButton.IsEnabled=run&&!stopping;}
  void UpdateClassHotkeyStatus(Telemetry t){
   int mask=0;int.TryParse(t.Get("ClassEnabledMask"),NumberStyles.Integer,C,out mask);
   var names=new[]{"BODY","HEAD","TEAMMATE","AI","TOOL","DOWN","FYB"};
   var states=names.Select((name,i)=>name+":"+(((mask&(1<<i))!=0)?"开":"关"));
   classHotkeyStatus.Text="运行时类别状态："+string.Join(" | ",states)+" | 快捷键切换次数："+t.Get("ClassHotkeyToggleCount")+"（仅影响目标选择）";
  }
  void Tick(){try{string line;int n=0;bool changed=false;Tuple<int,string> entry;while(n++<300&&messages.TryDequeue(out entry)){Interlocked.Decrement(ref queuedMessages);if(entry.Item1!=sessionGeneration)continue;line=entry.Item2;changed=true;logLines.Enqueue(DateTime.Now.ToString("HH:mm:ss")+" "+line);while(logLines.Count>250)logLines.Dequeue();if(line.StartsWith("[PERF] ")){var t=Telemetry.Parse(line);UpdateClassHotkeyStatus(t);if(puzzleStatus!=null)puzzleStatus.Text="运行状态："+(t.Get("PuzzleRunning")=="1"?"播放中":"待机 / 已停止")+" | 进度 "+t.Get("PuzzlePointIndex")+"/"+t.Get("PuzzlePointCount")+" | 快照 #"+t.Get("PuzzleSnapshotRevision")+" | 重载 "+t.Get("PuzzleReloads")+" / 错误 "+t.Get("PuzzleReloadErrors")+" | 写入 "+t.Get("PuzzleWritten")+" | 队列 "+t.Get("PuzzleQueueDepth")+" / 峰值 "+t.Get("PuzzleMaxQueueDepth")+" | 背压 "+t.Get("PuzzleBackpressure")+" | 延迟写入 "+t.Get("PuzzleLateWrites")+" | 已取消 "+t.Get("PuzzleStops");history.Add(t);if(history.Count>600)history.RemoveAt(0);if(sampleUntil.HasValue)sample.Add(t);study?.Add(t);permissionStatus.Text="桌面："+PermissionLabel()+" | 核心："+t.Get("HostIntegrity")+" | 前台："+t.Get("ForegroundIntegrity")+" | 权限差异："+(t.Get("UIPIMismatch")=="1"?"检测到":"未确认或无");if(!stopping&&Running())status.Text=sessionBenchmark>0?"只读 Benchmark 运行中":"推理运行中";foreach(var kv in metrics){string value=t.Get(kv.Key);kv.Value.Text=value=="NA"?"未测量":value=="READY"?"已就绪":value=="WARMUP"?"采样中":value=="NO_SAMPLE"?"无有效样本":value=="MANUAL"?"手动":value;}perfDetails.Text="后端："+t.Get("Provider")+"\n预处理："+t.Get("Preprocess")+" | 后处理："+t.Get("Postprocess")+"\n推理 P50/P95/P99/Max："+t.Get("InferenceP50/P95/P99/Max")+"\n帧龄："+t.Get("InferEndAge")+" | 读取："+t.Get("Readback/s")+" FPS | 准星："+t.Get("CrosshairFound")+"（"+t.Get("CrosshairOrigin")+"） | 准星队列覆盖："+t.Get("CrosshairQueueOverwrites")+" | 限频："+t.Get("InferenceCapFPS")+" | GPU反馈："+t.Get("GPUObserved")+"% | 自适应有效："+t.Get("GPUAdaptiveFresh")+"\n回调完成："+t.Get("CallbackCompleted")+" | 共享输入就绪："+t.Get("GpuInputReady")+" | GPU 完成："+t.Get("GpuInputCompleted")+" | GPU 池丢弃："+t.Get("GpuPoolDrops");DrawGraph();}else if(line.StartsWith("[CONFIG] Live settings applied")&&pendingRevision!=0&&line.Contains("revision="+pendingRevision.ToString(C)+" |")){bool restart=startedSettings!=null&&Settings.Specs.Any(s=>!s.Live&&lastSaved[s.Key]!=startedSettings[s.Key]);bool puzzleNext=startedSettings!=null&&startedSettings["puzzle_enabled"]=="true"&&lastSaved["puzzle_enabled"]=="true";applyStatus.Text="核心确认已应用 #"+pendingRevision+(puzzleNext?"；最新轨迹快照已保存，下一次双键触发加载":"")+(restart?"；启动项仍需重启":"");pendingRevision=0;}else if(line.StartsWith("[CONFIG] Live update rejected")){applyStatus.Text="核心拒绝更新："+line;pendingRevision=0;}else if(line.StartsWith("[ERROR]")){study?.Invalidate("核心错误");status.Text=line;}}
    int dropped=Interlocked.Exchange(ref droppedMessages,0);if(dropped>0){study?.Invalidate("GUI 日志队列发生丢弃");logLines.Enqueue("[UI] 日志队列已丢弃 "+dropped+" 条消息");changed=true;}if(changed){logBox.Text=string.Join(Environment.NewLine,logLines);logBox.ScrollToEnd();}if(pendingRevision!=0&&DateTime.Now-pendingAt>TimeSpan.FromSeconds(15)){applyStatus.Text="未收到核心确认；检查日志（加载模型期间可能延迟）";pendingRevision=0;}if(child!=null&&child.HasExited&&messages.IsEmpty)Finish();else if(stopping&&Running()&&DateTime.Now-stopAt>TimeSpan.FromSeconds(6)){status.Text="正常退出超时，正在强制终止";child.Kill();}if(sampleUntil.HasValue){double left=(sampleUntil.Value-DateTime.Now).TotalSeconds;sampleStatus.Text=left>0?"采样中："+Math.Ceiling(left)+" 秒":"采样完成："+sample.Count+" 个实际统计点";if(left<=0)sampleUntil=null;}UpdateStudy();if(!gpuBusy&&DateTime.Now-gpuAt>TimeSpan.FromSeconds(2)){gpuBusy=true;gpuAt=DateTime.Now;_ = ReadGpu();}}catch(Exception e){if(DateTime.Now-lastMonitorError>TimeSpan.FromSeconds(30)){lastMonitorError=DateTime.Now;Program.LogException(host,e,"Tick");}status.Text="监控错误："+e.Message;}}
  [System.Runtime.InteropServices.DllImport("kernel32.dll")] static extern ulong GetTickCount64();
  async Task ReadGpu(){int pid=Running()?child.Id:0;int observed=-1;ulong stamp=0;try{string str=await Task.Run(()=>{var byEngine=new Dictionary<string,double>();double mem=0;bool known=false;using(var q=new ManagementObjectSearcher("SELECT Name,UtilizationPercentage FROM Win32_PerfFormattedData_GPUPerformanceCounters_GPUEngine")){foreach(ManagementObject o in q.Get()){using(o){string n=Convert.ToString(o["Name"],C);int i=n.IndexOf("luid_",StringComparison.OrdinalIgnoreCase);if(i<0)continue;string k=n.Substring(i);double v=Convert.ToDouble(o["UtilizationPercentage"],C);double old;byEngine.TryGetValue(k,out old);byEngine[k]=old+v;known=true;}}}try{using(var q=new ManagementObjectSearcher("SELECT DedicatedUsage FROM Win32_PerfFormattedData_GPUPerformanceCounters_GPUAdapterMemory"))foreach(ManagementObject o in q.Get())using(o)mem+=Convert.ToDouble(o["DedicatedUsage"],C);}catch{}if(known){observed=(int)Math.Round(Math.Min(100,Math.Max(0,byEngine.Values.Max())));stamp=GetTickCount64();}return known?"GPU 最繁忙引擎（系统全部适配器） "+observed.ToString(C)+"% | 专用显存合计 "+(mem/1073741824).ToString("F2",C)+" GB":"GPU 监测不可用";});gpuStatus.Text=str;if(pid!=0&&observed>=0&&Running()&&child.Id==pid)Settings.Atomic(IOPath.Combine(host,"gpu_load.dat"),pid.ToString(C)+" "+stamp.ToString(C)+" "+observed.ToString(C));}catch{gpuStatus.Text="GPU 监测或反馈不可用（回退固定限频）";}finally{gpuBusy=false;}}
  void DrawGraph(){if(graph==null)return;graph.Children.Clear();double w=graph.ActualWidth,h=graph.ActualHeight;if(w<10||h<10)return;var data=history.Skip(Math.Max(0,history.Count-60)).ToArray();if(data.Length<2)return;double max=Math.Max(30,data.SelectMany(t=>new[]{t.Number("WGCFrame/s"),t.Number("Inference/s")}).Where(v=>!double.IsNaN(v)).DefaultIfEmpty(30).Max());foreach(var pair in new[]{new[]{"WGCFrame/s","#70ACFF"},new[]{"Inference/s","#50DCB1"}}){var p=new Polyline{Stroke=(Brush)new BrushConverter().ConvertFromString(pair[1]),StrokeThickness=2};for(int i=0;i<data.Length;i++){var v=data[i].Number(pair[0]);if(!double.IsNaN(v)&&v>=0)p.Points.Add(new Point(6+i*(w-12)/(data.Length-1),h-6-v/max*(h-12)));}graph.Children.Add(p);}}
  void Export(){var data=sample.Count>0?sample.ToArray():history.ToArray();if(data.Length==0)throw new Exception("没有性能采样数据");var sd=new SaveFileDialog{Filter="CSV (*.csv)|*.csv",FileName="performance-"+DateTime.Now.ToString("yyyyMMdd-HHmmss")+".csv"};if(sd.ShowDialog()!=true)return;var keys=new[]{"V3LatencyMode","V3EffectiveLatencyMs","V3LatencySamples","V3LatencyState","V3AutoLatencyMs","V3SoftwareFrameAgeMs","V3SoftwareMedianMs","V3DownstreamLatencyMs","V3ManualLatencyMs","V3LastAppliedLatencyMs","V3MaxStepLimit","MakcuPidRateLimitHz","MakcuPidWriteHz","MakcuTimingSamples","MakcuQueueWaitP50/P95/Max","CaptureBackend","CaptureTimestamp","CaptureTimestampSource","CapturePipeline","GDIPollIntervalMs","CaptureFrame/s","WGCFrame/s","Readback/s","InferenceRateSkipped","Inference/s","Inference","InferenceP50/P95/P99/Max","InferInputAge","InferEndAge","PerfTickMs","PerfSequence","RunSamples","ResultAgeP50","ResultAgeP95","ResultAgeP99","ResultAgeMax","Preprocess","Postprocess","InferenceCapFPS","GPUObserved","GPUAdaptiveFresh","CallbackCompleted","GpuInputReady","GpuInputFrames","GpuInputCompleted","GpuRemoteExecution","GpuPrepStarted","GpuPrepFinished","GpuInferStarted","GpuInferReturned","GpuPoolDrops","GpuSrvCreates","GpuSyncMode","GpuSyncWaitLastMs","GpuBridgeCopies","GpuBridgeFailures","GpuBridgeCopyBindLastMs","GpuBridgeSync","GpuBridgeBinding","GpuBridgeAcquireEnqueueLastMs","GpuBridgeCopyEnqueueLastMs","GpuBridgeReleaseEnqueueLastMs","GpuBridgeWaitLastMs","GpuBridgeBindLastMs","AsyncWakeMode","AsyncDispatchPriority","AsyncCompletionPriority","AsyncScheduleSamples","GpuScheduleSamples","GpuMutexWaitP50/P95/Max","GpuSyncWaitP50/P95/Max","CallbackWakeP50/P95/Max","CallbackLockP50/P95/Max","SubmitCallP50/P95/Max","DispatchWaitP50/P95/Max","GpuStateReuse","CaptureLockP50/P95/Max","CaptureFlushP50/P95/Max","GpuSubmitP50/P95/Max","GpuTimestampProfile","GpuShaderSamples","GpuShaderP50/P95/Max","OVOpProfile","OVProfileSamples","OVOpSumP50/P95/Max","OVProfileReadP50/P95/Max","OVProfileNodesAvg","DxgiApi","GpuCpuSidecar","PixelInput","Provider"};var lines=new List<string>{"Time,"+string.Join(",",keys)};foreach(var t in data)lines.Add(t.At.ToString("o")+","+string.Join(",",keys.Select(k=>"\""+t.Get(k).Replace("\"","\"\"")+"\"")));File.WriteAllLines(sd.FileName,lines,new UTF8Encoding(true));sampleStatus.Text="已导出 "+data.Length+" 个样本";}
  void OpenFolder(string path){Directory.CreateDirectory(path);Process.Start(new ProcessStartInfo{FileName="explorer.exe",Arguments=Quote(path),UseShellExecute=true});}
  void Error(Exception e){
   string detail=e.Message;
   var path=Program.LogException(host,e,"UI");if(path!=null)detail+="\n\n详细异常日志："+path;
   Error(detail);
  }
  void Error(string s){status.Text=s;MessageBox.Show(s,"CSAssist",MessageBoxButton.OK,MessageBoxImage.Warning);}
  void KeyHandler(object s,KeyEventArgs e){if(Keyboard.FocusedElement is TextBox focused&&Equals(focused.Tag,"hotkey-capture"))return;if(e.Key==Key.F5){e.Handled=true;_ = Start();}else if(e.Key==Key.F6){e.Handled=true;Stop();}else if(e.Key==Key.S&&(Keyboard.Modifiers&ModifierKeys.Control)!=0){e.Handled=true;try{Apply();}catch(Exception x){Error(x);}}}
  void OnClosing(object s,System.ComponentModel.CancelEventArgs e){if(starting){e.Cancel=true;status.Text="模型检查中，请先等待检查结束";return;}if(Running()){e.Cancel=true;closing=true;Stop();return;}timer.Stop();}
 }
 internal static class AccessibilityExtensions {public static void AutomationPropertiesName(this Control c,string name){System.Windows.Automation.AutomationProperties.SetName(c,name);}}
}
