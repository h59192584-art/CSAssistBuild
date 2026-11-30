using System;
using System.Collections;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Text;
using System.Web.Script.Serialization;
namespace CSAssist.Desktop {
 internal sealed class PuzzleJson {
  static readonly CultureInfo C=CultureInfo.InvariantCulture;
  internal sealed class Point {public double T,X,Y,M;}
  internal readonly List<Point> Points=new List<Point>();
  internal double Rate,ScaleX,ScaleY;
  static double Number(Dictionary<string,object> p,string key,bool required=true,double fallback=0) {
   object v;if(!p.TryGetValue(key,out v)){if(required)throw new InvalidDataException("缺少字段 "+key);return fallback;}
   if(!(v is int||v is long||v is decimal||v is double||v is float))throw new InvalidDataException(key+" 必须是数字");
   double n=Convert.ToDouble(v,C);if(double.IsNaN(n)||double.IsInfinity(n))throw new InvalidDataException(key+" 必须是有限数");return n;
  }
  internal static PuzzleJson Parse(string json,double rate,double sx,double sy){
   if(!(rate>=0.1&&rate<=1&&sx>=0.1&&sx<=3&&sy>=0.1&&sy<=3))throw new InvalidDataException("倍率超出范围");
   var serializer=new JavaScriptSerializer{MaxJsonLength=16*1024*1024,RecursionLimit=32};
   var root=serializer.DeserializeObject(json) as Dictionary<string,object>;
   object raw;if(root==null||!root.TryGetValue("trajectory",out raw)||!(raw is IList))throw new InvalidDataException("JSON 缺少 trajectory 数组");
   var rows=(IList)raw;if(rows.Count==0||rows.Count>100000)throw new InvalidDataException("轨迹点数必须为 1～100000");
   var result=new PuzzleJson{Rate=rate,ScaleX=sx,ScaleY=sy};double previous=-1;
   foreach(object item in rows){
    var p=item as Dictionary<string,object>;if(p==null)throw new InvalidDataException("轨迹点必须为对象");
    var point=new Point{T=Number(p,"time_ms"),X=Number(p,"dx"),Y=Number(p,"dy"),M=Number(p,"speed_multiplier",false,1)};
    if(point.T<0||point.T<previous||point.T>600000||point.M<0||point.M>100||
        Math.Abs(point.X*point.M*sx)>10000||Math.Abs(point.Y*point.M*sy)>10000)
      throw new InvalidDataException("轨迹时间必须非递减且不超过 600000ms；倍率或单步位移超限");
    previous=point.T;result.Points.Add(point);
   }
   return result;
  }
  internal static PuzzleJson Load(string path,double rate,double sx,double sy){
   var f=new FileInfo(path);if(!f.Exists||f.Length>16*1024*1024)throw new InvalidDataException("JSON 文件不存在或超过 16MB");
   return Parse(File.ReadAllText(path,Encoding.UTF8),rate,sx,sy);
  }
  // Generate immutable, bounded stages using the existing V2 snapshot format.
  // A positive speed means downward nominal screen pixels per second.
  internal static PuzzleJson FromStages(string text,double pixelsPerCount){
   if(double.IsNaN(pixelsPerCount)||double.IsInfinity(pixelsPerCount)||pixelsPerCount<0.01||pixelsPerCount>10)
    throw new InvalidDataException("Scale Y 必须为 0.01～10");
   var stages=(text??"").Split(';');
   if(stages.Length<1||stages.Length>64)throw new InvalidDataException("阶段数量必须为 1～64");
   var result=new PuzzleJson{Rate=1,ScaleX=1,ScaleY=1};double start=0;
   foreach(var stage in stages){
    var fields=stage.Trim().Split(',');double speed,seconds;
    if(fields.Length!=2||!double.TryParse(fields[0],NumberStyles.Float,C,out speed)||!double.TryParse(fields[1],NumberStyles.Float,C,out seconds)||
       double.IsNaN(speed)||double.IsInfinity(speed)||double.IsNaN(seconds)||double.IsInfinity(seconds)||speed<0||speed>5000||seconds<0.001||seconds>600)
     throw new InvalidDataException("每阶段为 速度,秒数；速度0～5000，时间0.001～600秒");
    double duration=seconds*1000;
    if(start+duration>600000+1e-7)throw new InvalidDataException("总持续时间不能超过600秒");
    int steps=(int)Math.Ceiling(duration/10);
    double prev=0;
    for(int i=1;i<=steps;i++){
     double elapsed=Math.Min(duration,i*10.0);
     if(elapsed<=prev)continue;
     double end=Math.Min(600000,start+elapsed);
     result.Points.Add(new Point{T=end,X=0,Y=(speed*(elapsed-prev)/1000)/pixelsPerCount,M=1});
     prev=elapsed;
    }
    start+=duration;
   }
   return result;
  }
  internal string Snapshot(long revision){
   if(revision<=0)throw new InvalidDataException("轨迹快照版本必须大于零");
   var b=new StringBuilder();
   b.AppendLine("CSASSIST_TRAJECTORY_V2");b.AppendLine(string.Join(" ",new[]{revision.ToString(C),Rate.ToString("R",C),ScaleX.ToString("R",C),ScaleY.ToString("R",C),Points.Count.ToString(C)}));
   foreach(var p in Points)b.AppendLine(string.Join(" ",new[]{p.T.ToString("R",C),p.X.ToString("R",C),p.Y.ToString("R",C),p.M.ToString("R",C)}));
   return b.ToString();
  }
  internal double DurationMs{get{return Points[Points.Count-1].T/Rate;}}
  internal static void SelfTest(){
   var staged=FromStages("100,0.025;0,0.015;20,0.11",2);double dy=0;foreach(var step in staged.Points){if(step.X!=0||step.Y<0)throw new Exception("stage direction");dy+=step.Y;}if(Math.Abs(staged.DurationMs-150)>1e-8||Math.Abs(dy-2.35)>1e-8||staged.Points.Count!=16)throw new Exception("stage timing / units");
   bool invalidStage=false;try{FromStages("10,-1",1);}catch(InvalidDataException){invalidStage=true;}if(!invalidStage)throw new Exception("invalid stage accepted");
   var p=Parse("{\"trajectory\":[{\"dx\":1.5,\"dy\":2,\"time_ms\":0},{\"dx\":-1,\"dy\":1,\"time_ms\":100,\"speed_multiplier\":0.5}]}",0.5,2,0.5);
   if(p.Points.Count!=2||p.DurationMs!=200||p.Points[0].M!=1||!p.Snapshot(42).Contains("42 0.5 2 0.5 2"))throw new Exception("Puzzle JSON/rate validation");
   bool bad=false;try{Parse("{\"trajectory\":[{\"dx\":1,\"dy\":1,\"time_ms\":20},{\"dx\":1,\"dy\":1,\"time_ms\":10}]}",1,1,1);}catch(InvalidDataException){bad=true;}if(!bad)throw new Exception("Puzzle timestamp order validation");
  }
 }
}
