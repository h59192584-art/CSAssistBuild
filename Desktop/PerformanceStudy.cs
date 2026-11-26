using System;
using System.Collections.Generic;
using System.Globalization;
using System.Linq;
using System.Text;

namespace CSAssist.Desktop {
 // Read-only measurement of software pipeline; no device control or target tracking.
 internal sealed class PerformanceStudy {
  static readonly CultureInfo C=CultureInfo.InvariantCulture;
  public readonly ulong Begin,End; public readonly int Seconds,Revision,Benchmark;
  public readonly Dictionary<string,string> Config;
  readonly List<Telemetry> rows=new List<Telemetry>(); string signature; double lastSeq=-1,lastTick=-1; string issue;
  public PerformanceStudy(ulong now,int seconds,Dictionary<string,string> config,int revision=0,int benchmark=0){Revision=revision;Benchmark=benchmark;if(seconds!=30&&seconds!=60&&seconds!=120)throw new ArgumentOutOfRangeException("seconds");Begin=now+5000;End=Begin+(ulong)seconds*1000;Seconds=seconds;Config=new Dictionary<string,string>(config);}
  static bool Finite(double d){return !double.IsNaN(d)&&!double.IsInfinity(d);}
  static bool Range(double d,double lo,double hi){return Finite(d)&&d>=lo&&d<=hi;}
  public static bool Same(IDictionary<string,string> a,IDictionary<string,string> b){return a!=null&&b!=null&&a.Count==b.Count&&a.All(k=>b.ContainsKey(k.Key)&&b[k.Key]==k.Value);}
  public void Add(Telemetry t){
   double time=t.Number("PerfTickMs"),seq=t.Number("PerfSequence");
   if(!Range(time,0,9e15)||!Range(seq,1,9e15)){issue="核心缺少有效采样时间戳";return;}
   if(time<=Begin||time>End)return;
   double duration=t.Number("PerfWindowMs");if(!Range(duration,500,2500)||time-duration<Begin)return;
   if(t.Number("ConfigRevision")!=Revision||t.Number("BenchmarkFPS")!=Benchmark||t.Get("PerfOverflow")!="0"){issue="配置版本、测试模式或采样缓冲区不一致";return;}
   if(t.Get("AssistConfigured")!="0"){issue="测量必须关闭设备输出";return;}
   if(t.Fields.ContainsKey("ERROR")||t.Get("ReadbackFailed")=="1"){issue="核心发生错误";return;}
   string sig=string.Join("|",new[]{"Provider","ModelInputSize","PreprocessBackend","GpuInputReady","CaptureMode","CaptureRoi"}.Select(t.Get));
   if(signature==null)signature=sig;else if(signature!=sig)issue="采样期间实际后端或采集配置变化";
   if(seq<=lastSeq||time<=lastTick){issue="重复或乱序统计";return;}
   if(lastSeq>=0&&seq!=lastSeq+1)issue="核心统计序列缺失";
   lastSeq=seq;lastTick=time;
   if(rows.Count>=Seconds+4){issue="统计窗口数量异常";return;}
   rows.Add(t);
  }
  public void Invalidate(string reason){issue=reason;}
  static double Quantile(IEnumerable<double> values,double p){var a=values.Where(Finite).OrderBy(x=>x).ToArray();if(a.Length==0)return double.NaN;double n=(a.Length-1)*p;int i=(int)Math.Floor(n);return a[i]+(a[Math.Min(i+1,a.Length-1)]-a[i])*(n-i);}
  public sealed class Result {
   public bool Valid; public string Reason,Text; public double Fps=double.NaN,Age=double.NaN; public DateTime At;
   public Dictionary<string,string> Config; public int Count,Active,Benchmark;
   public bool CanFillFps{get{return Valid&&Benchmark==0&&Range(Fps,30,180);}}
   public bool CanUseProxy{get{return Valid&&Benchmark==0&&Range(Age,0,150);}}
  }
  public Result Complete(){
   var valid=rows.Where(t=>Range(t.Number("WindowInferenceFPS"),0,1000)&&Range(t.Number("WGCFrame/s"),0,1000)).ToArray();
   var active=valid.Where(t=>t.Number("WindowInferenceFPS")>0&&Range(t.Number("RunSamples"),1,1000)&&Range(t.Number("ResultAgeP50"),0,10000)&&Range(t.Number("ResultAgeP95"),0,10000)).ToArray();
   var r=new Result{At=DateTime.Now,Config=new Dictionary<string,string>(Config),Count=valid.Length,Active=active.Length,Benchmark=Benchmark};
   r.Fps=Quantile(valid.Select(t=>t.Number("WindowInferenceFPS")),.5);
   r.Age=Quantile(active.Select(t=>t.Number("ResultAgeP50")),.5);
   r.Valid=issue==null&&valid.Length>=Math.Ceiling(Seconds*.8)&&active.Length>=Math.Ceiling(Seconds*.8);
   r.Reason=r.Valid?"有效（仅软件诊断）":issue??"有效统计窗口或活动推理窗口不足 80%";
   Func<double,string> fmt=v=>Finite(v)?v.ToString("F2",C):"未知";
   var sb=new StringBuilder();sb.AppendLine("V1.39 软件性能采样 | "+r.At.ToString("s"));sb.AppendLine("状态："+r.Reason+"；目标 "+Seconds+" 秒；有效窗口 "+r.Count+"；活动窗口 "+r.Active);
   sb.AppendLine("测试模式："+(Benchmark>0?"只读 Benchmark "+Benchmark+" FPS 上限":"普通只读会话")+"；配置版本："+Revision);sb.AppendLine("实际后端 / 输入 / 预处理 / 共享输入 / 采集模式 / ROI："+(signature??"未知"));
   sb.AppendLine("模型："+Config["model"]);sb.AppendLine("模型尺寸："+Config["model_size"]+"；ROI："+Config["roi"]);
   sb.AppendLine("采集 FPS 窗口中位数："+fmt(Quantile(valid.Select(t=>t.Number("WGCFrame/s")),.5)));
   sb.AppendLine("推理 FPS 窗口中位数："+fmt(r.Fps));
   sb.AppendLine("推理耗时（EMA 窗口中位数，ms）："+fmt(Quantile(active.Select(t=>t.Number("Inference")),.5)));
   sb.AppendLine("预处理 / 后处理（EMA 窗口中位数，ms）："+fmt(Quantile(active.Select(t=>t.Number("Preprocess")),.5))+" / "+fmt(Quantile(active.Select(t=>t.Number("Postprocess")),.5)));
   sb.AppendLine("结果处理入口帧龄 P50 的窗口中位数（ms）："+fmt(r.Age));
   sb.AppendLine("结果处理入口帧龄 P95 / P99 的窗口中位数（ms）："+fmt(Quantile(active.Select(t=>t.Number("ResultAgeP95")),.5))+" / "+fmt(Quantile(active.Select(t=>t.Number("ResultAgeP99")),.5)));
   sb.AppendLine("这些是逐秒窗口统计的中位数，不是全程逐帧百分位。静止窗口不会被从 FPS 中排除。");
   sb.AppendLine("未测量：外部硬件响应、X/Y 增益、测量噪声。软件帧龄并非真实闭环延迟。");
   sb.AppendLine("采样仅用于关闭输出的离线软件诊断；不代表触发控制时的实际帧率。");
   sb.AppendLine("配置快照（不含设备地址）：");foreach(var k in new[]{"model_size","roi","capture","backend","requests","ov_async","ov_remote","ov_int8","preview","idle_inference_fps","active_inference_fps","adaptive_gpu"})sb.AppendLine(k+"="+Config[k]);
   sb.AppendLine("原始窗口 CSV");var keys=new[]{"PerfTickMs","PerfSequence","PerfWindowMs","WindowInferenceFPS","ConfigRevision","BenchmarkFPS","PerfOverflow","CapturePipeline","WGCFrame/s","Readback/s","InferenceCapFPS","InferenceRateSkipped","DispatchWaitP50/P95/Max","Inference/s","RunSamples","Inference","Preprocess","Postprocess","ResultAgeP50","ResultAgeP95","ResultAgeP99","ResultAgeMax","GPUObserved"};sb.AppendLine(string.Join(",",keys));foreach(var t in rows)sb.AppendLine(string.Join(",",keys.Select(t.Get)));
   r.Text=sb.ToString();return r;
  }
  public static void SelfTest(){
   var c=Settings.Defaults(System.IO.Path.GetTempPath());
   var s=new PerformanceStudy(1000,30,c);
   Func<int,int,Telemetry> t=(i,f)=>Telemetry.Parse("[PERF] PerfTickMs="+(6000+i*1000)+" | PerfSequence="+i+" | PerfWindowMs=1000 | ConfigRevision=0 | BenchmarkFPS=0 | PerfOverflow=0 | AssistConfigured=0 | Provider=CPU | CaptureRoi=416 | WGCFrame/s=60 | WindowInferenceFPS="+f+" | RunSamples=50 | ResultAgeP50=9 | ResultAgeP95=12 | ResultAgeP99=14 | ResultAgeMax=16");
   s.Add(t(0,60)); // zero sequence is invalid, so use clean instance for baseline
   s=new PerformanceStudy(1000,30,c);for(int i=1;i<=30;i++)s.Add(t(i,60));
   var r=s.Complete();if(!r.Valid||r.Fps!=60||r.Age!=9||!r.CanFillFps||!r.CanUseProxy)throw new Exception("performance study baseline");
   var zero=new PerformanceStudy(1000,30,c);for(int i=1;i<=30;i++)zero.Add(t(i,i<15?0:60));if(zero.Complete().Valid)throw new Exception("zero coverage");
   var gap=new PerformanceStudy(1000,30,c);for(int i=1;i<=30;i++)if(i!=15)gap.Add(t(i,60));if(gap.Complete().Valid)throw new Exception("missing window");
   var slow=new PerformanceStudy(1000,30,c);for(int i=1;i<=30;i++)slow.Add(t(i,15));if(!slow.Complete().Valid||slow.Complete().CanFillFps)throw new Exception("out of range fps");
  }
 }
}
