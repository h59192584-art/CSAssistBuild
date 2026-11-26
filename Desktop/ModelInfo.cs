using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Xml;
namespace CSAssist.Desktop {
 // Minimal bounded ONNX protobuf reader: skips graph weights; never executes a model.
 internal sealed class ModelInfo {
  public int Size; public long Rows; public long Bytes; public bool Quantized;
  sealed class Tensor { public long Type; public List<long> Dims=new List<long>(); }
  static ulong Var(Stream s,long end) { ulong v=0; for(int i=0;i<10;i++){if(s.Position>=end)throw new InvalidDataException("截断的 ONNX"); int b=s.ReadByte(); if(b<0)throw new EndOfStreamException(); if(i==9&&(b&254)!=0)throw new InvalidDataException("无效 varint"); v|=(ulong)(b&127)<<(7*i);if((b&128)==0)return v;} throw new InvalidDataException("无效 varint"); }
  static long Limit(Stream s,long end) { ulong n=Var(s,end); if(n>(ulong)(end-s.Position))throw new InvalidDataException("ONNX 长度越界");return s.Position+(long)n; }
  static void Fields(Stream s,long end,Action<int,int,long> visit) { while(s.Position<end){ulong t=Var(s,end);int f=(int)(t>>3),w=(int)(t&7);if((t>>3)>536870911||f<=0)throw new InvalidDataException("无效 ONNX 字段");long e=s.Position; switch(w){case 0:visit(f,w,-1);if(s.Position==e)Var(s,end);break;case 1:if(end-s.Position<8)throw new InvalidDataException();s.Position+=8;break;case 2:long b=Limit(s,end);visit(f,w,b);if(s.Position>b)throw new InvalidDataException("ONNX 字段越界");s.Position=b;break;case 5:if(end-s.Position<4)throw new InvalidDataException();s.Position+=4;break;default:throw new InvalidDataException("不支持的 protobuf wire type");} } }
  static Tensor ReadValue(Stream s,long end) { var t=new Tensor(); Fields(s,end,(f,w,e)=>{ if(f==2&&w==2)Fields(s,e,(a,b,c)=>{ if(a==1&&b==2)Fields(s,c,(x,y,z)=>{if(x==1&&y==0)t.Type=(long)Var(s,c);else if(x==2&&y==2)Fields(s,z,(p,q,r)=>{if(p==1&&q==2){long d=-1;Fields(s,r,(u,v,k)=>{if(u==1&&v==0)d=(long)Var(s,r);});if(t.Dims.Count>=16)throw new InvalidDataException("模型维度过多");t.Dims.Add(d);}});});});});return t; }
  public static ModelInfo Read(string path) { if(Path.GetExtension(path).Equals(".xml",StringComparison.OrdinalIgnoreCase))return ReadIr(path); using(var s=new FileStream(path,FileMode.Open,FileAccess.Read,FileShare.Read)){var ins=new List<Tensor>();var outs=new List<Tensor>();int graphs=0;Fields(s,s.Length,(f,w,e)=>{if(f==7&&w==2){graphs++;Fields(s,e,(a,b,c)=>{if(a==11&&b==2){if(ins.Count>=1)throw new InvalidDataException("多输入模型不受支持");ins.Add(ReadValue(s,c));}else if(a==12&&b==2){if(outs.Count>=1)throw new InvalidDataException("多输出模型不受支持");outs.Add(ReadValue(s,c));}});}});if(graphs!=1||ins.Count!=1||outs.Count!=1)throw new InvalidDataException("要求一个 Graph、一个输入、一个输出");var i=ins[0];var o=outs[0];if((i.Type!=1&&i.Type!=10)||i.Dims.Count!=4||i.Dims[0]!=1||i.Dims[1]!=3||i.Dims[2]!=i.Dims[3]||!new long[]{256,320,416}.Contains(i.Dims[2]))throw new InvalidDataException("输入需 FP32/FP16 [1,3,S,S]，S=256/320/416");if((o.Type!=1&&o.Type!=10)||o.Dims.Count!=3||o.Dims[0]!=1||o.Dims[1]<=0||o.Dims[2]!=6)throw new InvalidDataException("输出需固定 FP32/FP16 [1,N,6]");return new ModelInfo{Size=(int)i.Dims[2],Rows=o.Dims[1],Bytes=s.Length};} }
  static ModelInfo ReadIr(string path) {
   string bin=Path.ChangeExtension(path,".bin");if(!File.Exists(bin)||new FileInfo(bin).Length==0)throw new InvalidDataException("缺少匹配的 IR .bin 权重文件");
   var doc=new XmlDocument{XmlResolver=null};using(var reader=XmlReader.Create(path,new XmlReaderSettings{DtdProcessing=DtdProcessing.Prohibit,XmlResolver=null,MaxCharactersInDocument=64*1024*1024}))doc.Load(reader);
   var ins=doc.SelectNodes("/net/layers/layer[@type='Parameter']");var outs=doc.SelectNodes("/net/layers/layer[@type='Result']");if(ins.Count!=1||outs.Count!=1)throw new InvalidDataException("IR 要求一个输入和输出");
   var ip=ins[0].SelectSingleNode("output/port") as XmlElement;var op=outs[0].SelectSingleNode("input/port") as XmlElement;
   if(ip==null||op==null||!new[]{"FP32","FP16"}.Contains(ip.GetAttribute("precision"))||!new[]{"FP32","FP16"}.Contains(op.GetAttribute("precision")))throw new InvalidDataException("IR 输入输出必须 FP32/FP16");
   var i=ip.SelectNodes("dim").Cast<XmlNode>().Select(x=>long.Parse(x.InnerText,System.Globalization.CultureInfo.InvariantCulture)).ToArray();var o=op.SelectNodes("dim").Cast<XmlNode>().Select(x=>long.Parse(x.InnerText,System.Globalization.CultureInfo.InvariantCulture)).ToArray();
   if(i.Length!=4||i[0]!=1||i[1]!=3||i[2]!=i[3]||!new long[]{256,320,416}.Contains(i[2])||o.Length!=3||o[0]!=1||o[1]<=0||o[2]!=6)throw new InvalidDataException("IR 固定输入/输出结构不兼容");
   bool q=doc.SelectNodes("/net/layers/layer[@type='FakeQuantize']/data[@levels='256' or @levels='255']").Count>0;
   return new ModelInfo{Size=(int)i[2],Rows=o[1],Bytes=new FileInfo(path).Length+new FileInfo(bin).Length,Quantized=q};
  }
  static byte[] V(ulong x){var b=new List<byte>();do{byte p=(byte)(x&127);x>>=7;if(x!=0)p|=128;b.Add(p);}while(x!=0);return b.ToArray();}
  static byte[] B(int f,params byte[][] items){byte[] v=items.SelectMany(x=>x).ToArray();return V((ulong)(f*8+2)).Concat(V((ulong)v.Length)).Concat(v).ToArray();}
  static byte[] N(int f,ulong n){return V((ulong)(f*8)).Concat(V(n)).ToArray();}
  static byte[] T(int f,params ulong[] ds){return B(f,B(2,B(1,N(1,1),B(2,ds.Select(d=>B(1,N(1,d))).ToArray()))));}
  public static void SelfTest(){string ir=Path.Combine(Path.GetTempPath(),Guid.NewGuid().ToString("N")+".xml");try{File.WriteAllBytes(Path.ChangeExtension(ir,".bin"),new byte[]{1});File.WriteAllText(ir,"<net><layers><layer type='Parameter'><output><port precision='FP32'><dim>1</dim><dim>3</dim><dim>256</dim><dim>256</dim></port></output></layer><layer type='FakeQuantize'><data levels='256'/></layer><layer type='Result'><input><port precision='FP32'><dim>1</dim><dim>300</dim><dim>6</dim></port></input></layer></layers></net>");var im=Read(ir);if(im.Size!=256||im.Rows!=300||!im.Quantized)throw new Exception("IR parser");}finally{File.Delete(ir);File.Delete(Path.ChangeExtension(ir,".bin"));}string p=Path.GetTempFileName();try{File.WriteAllBytes(p,B(7,T(11,1,3,320,320),T(12,1,300,6)));var m=Read(p);if(m.Size!=320||m.Rows!=300)throw new Exception("model parser");File.WriteAllBytes(p,B(7,T(11,1,3,352,352),T(12,1,300,6)));bool bad=false;try{Read(p);}catch(InvalidDataException){bad=true;}if(!bad)throw new Exception("model reject");File.WriteAllBytes(p,new byte[]{58,127,1});bad=false;try{Read(p);}catch(InvalidDataException){bad=true;}if(!bad)throw new Exception("truncated model reject");}finally{File.Delete(p);}}
 }
}
