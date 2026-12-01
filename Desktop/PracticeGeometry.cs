using System;
using System.Windows;
namespace CSAssist.Desktop {
 // Geometry for the program's own generated practice shapes only.
 internal static class PracticeGeometry {
  static bool Finite(double v){return !double.IsNaN(v)&&!double.IsInfinity(v);}
  internal static bool TryBuild(double w,double h,double sec,out Rect bounds){
   bounds=Rect.Empty;
   if(!Finite(w)||!Finite(h)||!Finite(sec)||w<40||h<40||sec<0)return false;
   double scale=0.2+0.8*(0.5+0.5*Math.Cos(sec*0.85));
   double aspect=0.65+0.35*Math.Sin(sec*0.53);
   double tw=Math.Min(w*0.28,h*0.28)*scale*aspect;
   double th=Math.Min(h*0.50,w*0.50)*scale;
   double tx=w/2+(w-tw)/2*0.8*Math.Sin(sec*1.1);
   double ty=h/2+(h-th)/2*0.7*Math.Sin(sec*0.73);
   if(!Finite(tw)||!Finite(th)||!Finite(tx)||!Finite(ty)||tw<=0||th<=0)return false;
   var b=new Rect(tx-tw/2,ty-th/2,tw,th);
   if(b.Left<0||b.Top<0||b.Right>w||b.Bottom>h)return false;
   bounds=b;return true;
  }
  internal static bool Contains(Rect b,Point p){
   return !b.IsEmpty&&Finite(b.X)&&Finite(b.Y)&&Finite(b.Width)&&Finite(b.Height)&&b.Width>0&&b.Height>0&&Finite(p.X)&&Finite(p.Y)&&b.Contains(p);
  }
  internal static void SelfTest(){
   void Check(bool ok,string name){if(!ok)throw new Exception("practice geometry: "+name);}
   Check(!TryBuild(0,300,0,out _),"zero canvas");
   Check(!TryBuild(double.NaN,300,0,out _),"nonfinite canvas");
   Check(!TryBuild(300,300,double.PositiveInfinity,out _),"nonfinite clock");
   Check(!Contains(Rect.Empty,new Point(0,0)),"empty rectangle");
   Check(!Contains(new Rect(0,0,0,20),new Point(0,10)),"zero width");
   var rect=new Rect(50,40,10,20);
   Check(Contains(rect,new Point(50,40))&&Contains(rect,new Point(60,60)),"boundary inclusive");
   Check(!Contains(rect,new Point(60.01,50))&&!Contains(rect,new Point(55,60.01)),"no outward padding");
   Check(!Contains(rect,new Point(double.NaN,50)),"nonfinite point");
   Check(TryBuild(600,300,0,out Rect big),"large shape");
   Check(TryBuild(600,300,Math.PI/0.85,out Rect small),"small shape");
   Check(small.Width<big.Width&&small.Height<big.Height,"automatic shrinking");
   var gate=new PracticeClickGate(0,100,0,true);
   Check(gate.Step(0,true,Contains(big,new Point(big.X+big.Width/2,big.Y+big.Height/2)))==PracticeClickGate.Action.Down,"local press");
   Check(gate.Step(1,true,Contains(Rect.Empty,new Point(0,0)))==PracticeClickGate.Action.Up,"invalid region releases");
   for(int i=0;i<1000;i++){
    double w=40+i*0.7,h=40+i*0.3;
    Check(TryBuild(w,h,i*0.11,out Rect b),"generated bounds inside canvas");
    Check(Contains(b,new Point(b.X+b.Width/2,b.Y+b.Height/2)),"shape center");
    Check(!Contains(b,new Point(b.Right+0.001,b.Y+b.Height/2)),"outside excluded");
   }
  }
 }
}
