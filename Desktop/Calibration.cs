using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Threading;

namespace CSAssist.Desktop {
 // Offline, deterministic control-system sandbox. No capture, network, serial or input API.
 internal static class Calibration {
  static readonly CultureInfo C=CultureInfo.InvariantCulture;
  public static double Clamp(double x,double lo,double hi){return Math.Max(lo,Math.Min(hi,x));}
  public sealed class Plant {
   public double Gain=1,DelayMs=20,Noise=.3,FitError=double.NaN; public string Source="模拟假设";
   public void Validate(){if(!(Gain>=.05&&Gain<=10&&DelayMs>=0&&DelayMs<=150&&Noise>=0&&Noise<=5))throw new InvalidDataException("模型范围：增益 0.05～10，延迟 0～150ms，噪声 0～5");}
  }
  public sealed class Params {
   public double Kp=.12,Ki=0,Kd=0,Smooth=.45,Deadzone=1.5,Filter=8,MaxMove=12;
   public Params Copy(){return (Params)MemberwiseClone();}
   public static Params From(Dictionary<string,string> d,string axis){return new Params{Kp=Num(d["kp_"+axis]),Ki=Num(d["ki_"+axis]),Kd=Num(d["kd_"+axis]),Smooth=Num(d["smooth"]),Deadzone=Num(d["deadzone"]),Filter=Num(d["derivative_filter_ms"]),MaxMove=Num(d["max_move"])};}
   public void WriteAxis(Dictionary<string,string> d,string a){d["kp_"+a]=Fmt(Kp);d["ki_"+a]=Fmt(Ki);d["kd_"+a]=Fmt(Kd);}
   public void WriteShared(Dictionary<string,string> d){d["smooth"]=Fmt(Smooth);d["deadzone"]=Fmt(Deadzone);d["derivative_filter_ms"]=Fmt(Filter);d["max_move"]=Fmt(MaxMove);}
  }
  public static double Num(string s){double n;if(!double.TryParse(s,NumberStyles.Float,C,out n)||double.IsNaN(n)||double.IsInfinity(n))throw new InvalidDataException("请输入有限数字："+s);return n;}
  public static string Fmt(double v){return v.ToString("0.######",C);}
  // A uniformly sampled external bench trace: command during sample i, observed position at i.
  // Fit displacement at i to delayed command from earlier samples. Separate training/holdout.
  public static Plant Identify(string path){
   var lines=File.ReadAllLines(path);if(lines.Length<81||lines.Length>100001||lines[0].Trim().TrimStart('\ufeff')!="time_ms,command,position")throw new InvalidDataException("CSV 表头须为 time_ms,command,position；至少 80 个样本，最多 100000");
   var t=new List<double>();var u=new List<double>();var y=new List<double>();foreach(var line in lines.Skip(1)){if(string.IsNullOrWhiteSpace(line))continue;var f=line.Split(',');if(f.Length!=3)throw new InvalidDataException("CSV 每行须有三列");t.Add(Num(f[0]));u.Add(Num(f[1]));y.Add(Num(f[2]));}
   int n=t.Count;if(n<80)throw new InvalidDataException("样本不足");double dt=(t[n-1]-t[0])/(n-1);if(!(dt>=2&&dt<=50))throw new InvalidDataException("采样间隔必须在 2～50ms");for(int i=1;i<n;i++)if(Math.Abs(t[i]-t[i-1]-dt)>.05*dt)throw new InvalidDataException("CSV 须等间隔采样（允许 5% 误差）");
   int lagMax=Math.Min((int)(150/dt)+1,n/8),split=n*2/3;double best=double.PositiveInfinity,bestGain=0;int bestLag=0;
   for(int lag=1;lag<=lagMax;lag++){double uu=0,uy=0;for(int i=lagMax;i<split;i++){double a=u[i-lag],b=y[i]-y[i-1];uu+=a*a;uy+=a*b;}if(uu<1e-8)continue;double gain=uy/uu;if(gain<.05||gain>10)continue;double loss=0;for(int i=lagMax;i<split;i++){double e=y[i]-y[i-1]-gain*u[i-lag];loss+=e*e;}if(loss<best){best=loss;bestGain=gain;bestLag=lag;}}
   if(bestLag==0)throw new InvalidDataException("不能辨识有效正增益，请使用带正负变化的独立台架记录");double ss=0,refss=0;for(int i=split;i<n;i++){double dy=y[i]-y[i-1],e=dy-bestGain*u[i-bestLag];ss+=e*e;refss+=dy*dy;}double ratio=Math.Sqrt(ss/Math.Max(1e-9,refss));if(refss<1e-8||ratio>.55)throw new InvalidDataException("留出数据拟合误差过高或无有效激励，不能可靠辨识");
   var residuals=new List<double>();for(int i=lagMax;i<split;i++)if(Math.Abs(u[i-bestLag])<1e-8)residuals.Add(Math.Abs(y[i]-y[i-1]));double noise=residuals.Count>=5?Math.Sqrt(residuals.Average(x=>x*x)/2):0.3;
   var p=new Plant{Gain=bestGain,DelayMs=(bestLag-1)*dt,Noise=Clamp(noise,0,5),FitError=ratio,Source="外部台架 CSV 拟合"};p.Validate();return p;
  }
  sealed class Axis {
   double integral,previous,output,derivative,fraction;bool has;
   public int Step(double error,double dt,Params p){
    dt=Clamp(dt,.001,.05);if(Math.Abs(error)<=p.Deadzone){integral=previous=output=derivative=fraction=0;has=false;return 0;}
    double rawD=has?(error-previous)/dt:0;derivative+=(1-Math.Exp(-dt/(Clamp(p.Filter,1,100)/1000)))*(rawD-derivative);double next=Clamp(integral+error*dt,-500,500);double raw=p.Kp*error+p.Ki*next+p.Kd*derivative;
    if(p.MaxMove>0&&((raw>p.MaxMove&&error>0)||(raw< -p.MaxMove&&error<0)))raw=p.Kp*error+p.Ki*integral+p.Kd*derivative;else integral=next;
    if(p.MaxMove>0)raw=Clamp(raw,-p.MaxMove,p.MaxMove);raw=Clamp(raw,-32767,32767);double alpha=1-Math.Pow(1-Clamp(p.Smooth,0,1),dt*60);output=alpha*raw+(1-alpha)*output;previous=error;has=true;
    double total=output+fraction,bounded=Clamp(total,-32767,32767);int q=(int)Math.Round(bounded,MidpointRounding.AwayFromZero);fraction=bounded==total?total-q:0;return q;
   }
  }
  public sealed class Metrics {public double Cost,Rms,Overshoot,Final,Settle,Travel;public bool Stable;public double[] Trace;}
  static Metrics Run(Params p,Plant plant,double fps,double amplitude,double gainScale,double extraDelay,int seed,double[] weights,bool trace){
   const double duration=2.4;double dt=1/fps,pos=0,ss=0,over=0,travel=0,osc=0,lastCommand=0,lastOutside=0,tail=0;int n=(int)(duration*fps),tailN=0;var q=new Queue<Tuple<double,double>>();var rng=new Random(seed);var ctrl=new Axis();var tr=trace?new double[n]:null;bool valid=true;
   for(int i=0;i<n;i++){double now=i*dt;while(q.Count>0&&q.Peek().Item1<=now+1e-9)pos+=q.Dequeue().Item2;double error=amplitude-pos,measured=error+(rng.NextDouble()*2-1)*plant.Noise;int cmd=ctrl.Step(measured,dt,p);q.Enqueue(Tuple.Create(now+dt+(plant.DelayMs+extraDelay)/1000,cmd*plant.Gain*gainScale));double norm=error/Math.Abs(amplitude);ss+=norm*norm;over=Math.Max(over,Math.Max(0,-error*Math.Sign(amplitude)/Math.Abs(amplitude)));travel+=Math.Abs(cmd)*plant.Gain/Math.Abs(amplitude);osc+=Math.Abs(cmd-lastCommand)*plant.Gain/Math.Abs(amplitude);lastCommand=cmd;if(Math.Abs(error)>Math.Max(2,Math.Abs(amplitude)*.05))lastOutside=now;if(i>=n*4/5){tail+=Math.Abs(norm);tailN++;}if(trace)tr[i]=error;if(Math.Abs(pos)>Math.Abs(amplitude)*5+50||!pos.IsFiniteCompat()){valid=false;break;}}
   double rms=Math.Sqrt(ss/n),final=tail/Math.Max(1,tailN),settle=lastOutside+dt;bool stable=valid&&final<=.12&&over<=.20&&settle<duration-.05;double cost=weights[0]*rms+weights[1]*over+weights[2]*final+weights[3]*settle/duration+weights[4]*osc+weights[5]*Math.Max(0,travel-1);if(!stable)cost+=5+10*final+5*over;return new Metrics{Cost=cost,Rms=rms,Overshoot=over,Final=final,Settle=settle,Travel=travel,Stable=stable,Trace=tr};
  }
  static double[] Weights(int mode){return mode==0?new[]{1.0,5.0,3.0,.35,.12,.2}:mode==2?new[]{2.6,2.5,3.0,.9,.035,.08}:new[]{2.0,3.5,3.0,.6,.07,.12};}
  static Metrics Evaluate(Params p,Plant plant,int fps,int mode,bool validation){double[] w=Weights(mode);var m=new Metrics{Stable=true};int count=0;foreach(var s in validation?new[]{new[]{.83,1.12,5.0,45.0},new[]{1.0,.83,13.0,-75.0},new[]{.67,1.20,8.0,28.0}}:new[]{new[]{1.0,1.0,0.0,60.0},new[]{.70,.85,10.0,-40.0},new[]{1.0,1.15,4.0,85.0}}){var a=Run(p,plant,Math.Max(20,fps*s[0]),s[3],s[1],s[2],(validation?53:13)+count,w,false);m.Cost+=a.Cost;m.Rms+=a.Rms;m.Overshoot=Math.Max(m.Overshoot,a.Overshoot);m.Final=Math.Max(m.Final,a.Final);m.Settle=Math.Max(m.Settle,a.Settle);m.Travel+=a.Travel;m.Stable &=a.Stable;count++;}m.Cost/=count;m.Rms/=count;m.Travel/=count;return m;}
  public sealed class Result {public Params X,Y;public Metrics BeforeX,BeforeY,AfterX,AfterY;public double[] BeforeTrace,AfterTrace;public bool Accepted;public int Evaluations;}
  static double Get(Params p,int i){switch(i){case 0:return p.Kp;case 1:return p.Ki;case 2:return p.Kd;case 3:return p.Smooth;case 4:return p.Deadzone;default:return p.Filter;}}
  static void Set(Params p,int i,double v){switch(i){case 0:p.Kp=v;break;case 1:p.Ki=v;break;case 2:p.Kd=v;break;case 3:p.Smooth=v;break;case 4:p.Deadzone=v;break;default:p.Filter=v;break;}}
  static readonly double[] Lower={.005,0,0,.1,.25,2},Upper={1.0,.8,.04,1,4,50};
  public static Result Tune(Params bx,Params by,Plant x,Plant y,int fps,int mode,double cap,CancellationToken token,Action<int> progress){
   x.Validate();y.Validate();if(fps<30||fps>180||cap<1||cap>50)throw new InvalidDataException("FPS 30～180，模拟输出上限 1～50");
   int evaluations=0;Func<Params,Params,double> score=(a,b)=>{token.ThrowIfCancellationRequested();evaluations++;if(evaluations%20==0)progress?.Invoke(evaluations);var mx=Evaluate(a,x,fps,mode,false);var my=Evaluate(b,y,fps,mode,false);return mx.Cost+my.Cost;};
   Params bestX=null,bestY=null;double best=double.PositiveInfinity;foreach(double seed in new[]{.08,.16,.28}){var a=bx.Copy();var b=by.Copy();for(int i=0;i<6;i++){Set(a,i,Clamp(Get(a,i),Lower[i],Upper[i]));Set(b,i,Clamp(Get(b,i),Lower[i],Upper[i]));}a.Kp=Clamp(seed/x.Gain,Lower[0],Upper[0]);b.Kp=Clamp(seed/y.Gain,Lower[0],Upper[0]);a.Ki=b.Ki=0;a.Kd=b.Kd=0;a.Smooth=b.Smooth=.65;a.Deadzone=b.Deadzone=Clamp(Math.Max(.5,Math.Max(x.Noise,y.Noise)*2),Lower[4],Upper[4]);a.Filter=b.Filter=8;a.MaxMove=b.MaxMove=cap;double current=score(a,b);double[] steps={.08,.12,.004,.15,.35,5};
    for(int round=0;round<6;round++){for(int dimension=0;dimension<9;dimension++){int i=dimension<6?dimension%3:dimension-3;foreach(int sign in new[]{-1,1}){var c=a.Copy();var d=b.Copy();if(dimension<3)Set(c,i,Clamp(Get(c,i)+sign*steps[i],Lower[i],Upper[i]));else if(dimension<6)Set(d,i,Clamp(Get(d,i)+sign*steps[i],Lower[i],Upper[i]));else{double v=Clamp(Get(c,i)+sign*steps[i],Lower[i],Upper[i]);Set(c,i,v);Set(d,i,v);}double cost=score(c,d);if(cost+1e-8<current){a=c;b=d;current=cost;}}}for(int i=0;i<steps.Length;i++)steps[i]*=.62;}
    if(current<best){best=current;bestX=a;bestY=b;}}
   token.ThrowIfCancellationRequested();var r=new Result{X=bestX,Y=bestY,BeforeX=Evaluate(bx,x,fps,mode,true),BeforeY=Evaluate(by,y,fps,mode,true),AfterX=Evaluate(bestX,x,fps,mode,true),AfterY=Evaluate(bestY,y,fps,mode,true),Evaluations=evaluations};r.Accepted=r.AfterX.Stable&&r.AfterY.Stable&&r.AfterX.Cost<=r.BeforeX.Cost*1.01&&r.AfterY.Cost<=r.BeforeY.Cost*1.01&&r.AfterX.Cost+r.AfterY.Cost<(r.BeforeX.Cost+r.BeforeY.Cost)*.99;r.BeforeTrace=Run(bx,x,fps,60,1,0,7,Weights(mode),true).Trace;r.AfterTrace=Run(bestX,x,fps,60,1,0,7,Weights(mode),true).Trace;return r;
  }
  public static void SelfTest(){var p=new Plant();var b=new Params{Kp=.035,Smooth=.25,MaxMove=12};var r=Tune(b,b,p,p,60,1,12,CancellationToken.None,null);if(!r.Accepted||r.AfterX.Cost>=r.BeforeX.Cost||r.X.MaxMove!=12||r.X.Smooth!=r.Y.Smooth)throw new Exception("calibration search regression");var r2=Tune(b,b,p,p,60,1,12,CancellationToken.None,null);if(r.X.Kp!=r2.X.Kp||r.AfterX.Cost!=r2.AfterX.Cost)throw new Exception("non-deterministic calibration");using(var c=new CancellationTokenSource()){c.Cancel();try{Tune(b,b,p,p,60,1,12,c.Token,null);throw new Exception("cancel ignored");}catch(OperationCanceledException){}}
   string file=Path.GetTempFileName();try{var rng=new Random(7);var cmd=Enumerable.Range(0,120).Select(i=>(double)rng.Next(-4,5)).ToArray();double pos=0;var lines=new List<string>{"time_ms,command,position"};for(int i=0;i<cmd.Length;i++){if(i>=3)pos+=1.5*cmd[i-3];lines.Add((i*10).ToString(C)+","+Fmt(cmd[i])+","+Fmt(pos));}File.WriteAllLines(file,lines);var fit=Identify(file);if(Math.Abs(fit.Gain-1.5)>.001||fit.DelayMs!=20||fit.FitError>.001)throw new Exception("plant identification regression");}finally{File.Delete(file);}}
 }
 internal static class FiniteExtensions {public static bool IsFiniteCompat(this double value){return !double.IsNaN(value)&&!double.IsInfinity(value);}}
}
