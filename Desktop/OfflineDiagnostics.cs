using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using Microsoft.Win32;

namespace CSAssist.Desktop {
 // Diagnostics accepts only the isolated synthetic benchmark CSV schema.
 internal static class OfflineDiagnostics {
  static readonly CultureInfo C=CultureInfo.InvariantCulture;
  internal sealed class Summary {
   public string Name; public int Count; public double Mean,P50,P95,P99,Max,StdDev;
   public override string ToString(){
    return string.Format(C,"{0,-18} n={1,5} | mean={2:F4} | P50={3:F4} | P95={4:F4} | P99={5:F4} | max={6:F4} | SD={7:F4} ms",Name,Count,Mean,P50,P95,P99,Max,StdDev);
   }
  }
  static double Percentile(double[] sorted,double q){return sorted[Math.Max(0,(int)Math.Ceiling(q*sorted.Length)-1)];}
  internal static Summary Describe(string name,IEnumerable<double> values){
   var a=values.OrderBy(x=>x).ToArray();
   if(a.Length==0||a.Any(x=>double.IsNaN(x)||double.IsInfinity(x)||x<0))throw new InvalidDataException("无效延迟样本");
   double mean=a.Average();
   return new Summary{Name=name,Count=a.Length,Mean=mean,P50=Percentile(a,.5),P95=Percentile(a,.95),P99=Percentile(a,.99),Max=a[a.Length-1],StdDev=Math.Sqrt(a.Average(x=>(x-mean)*(x-mean)))};
  }
  internal static string ReadReport(string path){
   if(new FileInfo(path).Length>16*1024*1024)throw new InvalidDataException("CSV 超过 16MB");
   var groups=new Dictionary<string,List<double>>(StringComparer.Ordinal);
   var ids=new HashSet<string>(StringComparer.Ordinal);
   var blocks=new Dictionary<int,HashSet<int>>();
   var handoff=new HashSet<int>();
   using(var reader=new StreamReader(path,Encoding.UTF8,true)){
    if(reader.ReadLine()!="test,block,sample,elapsed_ms")throw new InvalidDataException("仅支持独立基准工具生成的逐样本 CSV");
    int n=0;string line;
    while((line=reader.ReadLine())!=null){
     if(++n>50000)throw new InvalidDataException("样本数量超过上限");
     var f=line.Split(',');
     int block,index;double elapsed;
     if(f.Length!=4||!(f[0]=="tensor_allocate"||f[0]=="tensor_reuse"||f[0]=="thread_handoff")||
      !int.TryParse(f[1],NumberStyles.None,C,out block)||block<0||block>3||
      !int.TryParse(f[2],NumberStyles.None,C,out index)||index<0||
      !double.TryParse(f[3],NumberStyles.Float,C,out elapsed)||elapsed<0||elapsed>1000000||double.IsNaN(elapsed)||double.IsInfinity(elapsed)||
      !ids.Add(f[0]+"/"+block+"/"+index))
      throw new InvalidDataException("CSV 第 "+(n+1)+" 行无效或重复");
     if(f[0]=="thread_handoff"){
      if(block!=0||!handoff.Add(index))throw new InvalidDataException("无效线程样本索引");
     }else{
      string expected=(block==0||block==3)?"tensor_allocate":"tensor_reuse";
      if(f[0]!=expected)throw new InvalidDataException("无效 ABBA 测试块");
      if(!blocks.TryGetValue(block,out var indices))blocks.Add(block,indices=new HashSet<int>());
      if(!indices.Add(index))throw new InvalidDataException("重复块样本");
     }
     if(!groups.TryGetValue(f[0],out var list))groups.Add(f[0],list=new List<double>());
     list.Add(elapsed);
    }
   }
   if(groups.Count!=3)throw new InvalidDataException("CSV 缺少测试类别；不能作为完整报告");
   if(blocks.Count!=4)throw new InvalidDataException("缺少 ABBA 测试块");
   int perBlock=blocks[0].Count;
   if(perBlock<10||perBlock>2000||blocks.Values.Any(b=>b.Count!=perBlock||!Enumerable.Range(0,perBlock).All(b.Contains)))
    throw new InvalidDataException("Tensor 测试样本不完整");
   if((handoff.Count!=100&&handoff.Count!=10000)||!Enumerable.Range(0,handoff.Count).All(handoff.Contains))
    throw new InvalidDataException("线程测试样本不完整");
   var sb=new StringBuilder("独立合成计算基准；逐样本统计（ms）\n");
   foreach(var name in new[]{"tensor_allocate","tensor_reuse","thread_handoff"})sb.AppendLine(Describe(name,groups[name]).ToString());
   sb.AppendLine("仅描述本次合成计算和线程交接，不代表主程序或游戏控制延迟。");
   return sb.ToString();
  }
  internal static void SelfTest(){
   var s=Describe("test",new double[]{1,2,3,4});
   if(s.Count!=4||s.P50!=2||s.P95!=4||s.P99!=4||s.Mean!=2.5||Math.Abs(s.StdDev-Math.Sqrt(1.25))>1e-9)throw new Exception("diagnostic summary");
   var path=Path.Combine(Path.GetTempPath(),"CSAssist-bench-test-"+Guid.NewGuid().ToString("N")+".csv");
   try{
    const string valid="test,block,sample,elapsed_ms\n tensor_allocate,0,0,1\n";
    var good=new StringBuilder("test,block,sample,elapsed_ms\n");
    for(int block=0;block<4;block++)for(int i=0;i<10;i++)good.AppendLine(((block==0||block==3)?"tensor_allocate":"tensor_reuse")+","+block+","+i+",1");
    for(int i=0;i<100;i++)good.AppendLine("thread_handoff,0,"+i+",0.1");
    File.WriteAllText(path,good.ToString());
    if(!ReadReport(path).Contains("tensor_reuse"))throw new Exception("diagnostic read");
    foreach(var bad in new[]{good.ToString().Substring(0,good.ToString().LastIndexOf("thread_handoff",StringComparison.Ordinal)),valid,"test,block,sample,elapsed_ms\ntensor_allocate,0,0,NaN\n","test,block,sample,elapsed_ms\ntensor_allocate,0,0,1\ntensor_allocate,0,0,2\n"}){
     File.WriteAllText(path,bad);bool rejected=false;try{ReadReport(path);}catch(InvalidDataException){rejected=true;}
     if(!rejected)throw new Exception("invalid diagnostics accepted");
    }
   }finally{File.Delete(path);}
  }
 }
 internal sealed class OfflineDiagnosticsWindow:Window {
  readonly string exe,outputDir;
  readonly ComboBox device=new ComboBox{ItemsSource=new[]{"GPU","CPU"},SelectedIndex=0,MinWidth=85};
  readonly ComboBox side=new ComboBox{ItemsSource=new[]{"256","320","416","512","640"},SelectedIndex=4,MinWidth=85};
  readonly ComboBox samples=new ComboBox{ItemsSource=new[]{"100","250","500"},SelectedIndex=0,MinWidth=85};
  readonly Button start=new Button{Content="开始独立基准"},cancel=new Button{Content="取消",IsEnabled=false},load=new Button{Content="导入基准 CSV"},save=new Button{Content="保存报告",IsEnabled=false};
  readonly TextBlock status=new TextBlock{Text="就绪",TextWrapping=TextWrapping.Wrap};
  readonly TextBox result=new TextBox{IsReadOnly=true,AcceptsReturn=true,TextWrapping=TextWrapping.NoWrap,HorizontalScrollBarVisibility=ScrollBarVisibility.Auto,VerticalScrollBarVisibility=ScrollBarVisibility.Auto,FontFamily=new System.Windows.Media.FontFamily("Consolas")};
  CancellationTokenSource running;bool closeAfter;
  internal OfflineDiagnosticsWindow(string root){
   exe=Path.Combine(root,"OfflineBenchmark","OfflineBenchmark.exe");
   outputDir=Path.Combine(root,"BenchmarkReports");
   Title="V2.1.16 独立性能诊断";Width=950;Height=490;MinWidth=630;MinHeight=360;WindowStartupLocation=WindowStartupLocation.CenterOwner;
   var p=new DockPanel{Margin=new Thickness(16)};Content=p;
   var top=new StackPanel();DockPanel.SetDock(top,Dock.Top);p.Children.Add(top);
   top.Children.Add(new TextBlock{Text="仅测试合成图像计算和 CPU 线程交接。不开启采集、不加载游戏模型、不输出鼠标指令。",TextWrapping=TextWrapping.Wrap,Margin=new Thickness(0,0,0,12)});
   var row=new WrapPanel();
   foreach(var item in new[]{new KeyValuePair<string,Control>("设备",device),new KeyValuePair<string,Control>("尺寸",side),new KeyValuePair<string,Control>("每块样本",samples)}){
    row.Children.Add(new TextBlock{Text=item.Key,Margin=new Thickness(4,6,4,0)});item.Value.Margin=new Thickness(0,0,12,0);row.Children.Add(item.Value);
   }
   top.Children.Add(row);
   var buttons=new WrapPanel{Margin=new Thickness(0,10,0,8)};
   foreach(var b in new[]{start,cancel,load,save}){b.Padding=new Thickness(12,5,12,5);b.Margin=new Thickness(0,0,8,4);buttons.Children.Add(b);}
   top.Children.Add(buttons);top.Children.Add(status);p.Children.Add(result);
   start.Click+=async(s,e)=>await Run();
   cancel.Click+=(s,e)=>{if(running!=null){running.Cancel();cancel.IsEnabled=false;status.Text="正在取消独立测试";}};
   load.Click+=(s,e)=>{try{var d=new OpenFileDialog{Filter="基准数据 (*.csv)|*.csv"};if(d.ShowDialog(this)==true){result.Text=OfflineDiagnostics.ReadReport(d.FileName);save.IsEnabled=true;status.Text="已导入："+d.FileName;}}catch(Exception ex){status.Text=ex.Message;}};
   save.Click+=(s,e)=>{try{var d=new SaveFileDialog{Filter="文本报告 (*.txt)|*.txt",FileName="benchmark-report.txt"};if(d.ShowDialog(this)==true)File.WriteAllText(d.FileName,result.Text,new UTF8Encoding(true));}catch(Exception ex){status.Text=ex.Message;}};
   Closing+=(s,e)=>{if(running!=null){e.Cancel=true;closeAfter=true;running.Cancel();}};
  }
  async Task Run(){
   if(running!=null)return;
   if(!File.Exists(exe)){status.Text="缺少独立基准程序："+exe;return;}
   var d=(string)device.SelectedItem;var z=(string)side.SelectedItem;var n=(string)samples.SelectedItem;
   if(!(d=="GPU"||d=="CPU")||!new[]{"256","320","416","512","640"}.Contains(z)||!new[]{"100","250","500"}.Contains(n)){status.Text="无效测试选项";return;}
   string path=Path.Combine(outputDir,"benchmark-"+DateTime.Now.ToString("yyyyMMdd-HHmmss")+"-"+Guid.NewGuid().ToString("N")+".csv");
   running=new CancellationTokenSource();var token=running.Token;
   start.IsEnabled=load.IsEnabled=save.IsEnabled=device.IsEnabled=side.IsEnabled=samples.IsEnabled=false;cancel.IsEnabled=true;result.Clear();status.Text="独立测试运行中";
   try{
    Directory.CreateDirectory(outputDir);
    string output=await Task.Run(async()=>{
     token.ThrowIfCancellationRequested();
     using(var proc=new Process{StartInfo=new ProcessStartInfo{FileName=exe,WorkingDirectory=Path.GetDirectoryName(exe),Arguments="--device "+d+" --side "+z+" --samples "+n+" --csv \""+path+"\"",UseShellExecute=false,CreateNoWindow=true,RedirectStandardOutput=true,RedirectStandardError=true}}){
      if(!proc.Start())throw new InvalidOperationException("无法启动基准程序");
      var stdout=proc.StandardOutput.ReadToEndAsync();var stderr=proc.StandardError.ReadToEndAsync();
      try{
       var watch=Stopwatch.StartNew();
       while(!proc.WaitForExit(100)){
        token.ThrowIfCancellationRequested();
        if(watch.Elapsed>TimeSpan.FromMinutes(15))throw new TimeoutException("独立测试超时");
       }
       var outputText=await stdout.ConfigureAwait(false);var errorText=await stderr.ConfigureAwait(false);
       token.ThrowIfCancellationRequested();
       if(proc.ExitCode!=0)throw new InvalidOperationException("独立测试退出码 "+proc.ExitCode+"\n"+errorText);
       return outputText+"\n"+OfflineDiagnostics.ReadReport(path);
      }finally{
       if(!proc.HasExited){proc.Kill();if(!proc.WaitForExit(5000))throw new InvalidOperationException("基准进程停止失败");}
      }
     }
    },token);
    result.Text=output;save.IsEnabled=true;status.Text="完成，CSV："+path;
   }catch(OperationCanceledException){status.Text="测试已取消，未生成完整报告";}
   catch(Exception ex){status.Text="测试失败："+ex.Message;Program.LogException(outputDir,ex,"OfflineBenchmark");}
   finally{
    running.Dispose();running=null;start.IsEnabled=load.IsEnabled=device.IsEnabled=side.IsEnabled=samples.IsEnabled=true;cancel.IsEnabled=false;
    if(closeAfter)Close();
   }
  }
 }
}
