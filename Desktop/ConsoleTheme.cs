using System;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Data;
using System.Windows.Media;

namespace CSAssist.Desktop {
 // Presentation-only, static colors and layouts. Native input widgets keep
 // their system rendering; no global input or inference code is touched.
 internal static class ConsoleTheme {
  internal const string Base="Console.Base",Surface="Console.Surface",Text="Console.Text",Muted="Console.Muted",
   Line="Console.Line",Accent="Console.Accent",OnAccent="Console.OnAccent",Hover="Console.Hover",Selected="Console.Selected",
   Disabled="Console.Disabled",DisabledText="Console.DisabledText";
  static SolidColorBrush Brush(string hex){
   var b=new SolidColorBrush((Color)ColorConverter.ConvertFromString(hex));b.Freeze();return b;
  }
  internal static void Apply(Window window,bool dark){
   var keys=new[]{Base,Surface,Text,Muted,Line,Accent,OnAccent,Hover,Selected,Disabled,DisabledText};
   var light=new[]{"#F3F6FA","#FFFFFF","#172335","#526174","#D4DDE8","#205CC3","#FFFFFF","#E7EFFC","#DDE9FD","#E8EDF3","#667385"};
   var night=new[]{"#121923","#1D2734","#E8EEF7","#B1BED0","#39485D","#79B1FF","#10243E","#2A3B50","#304B6B","#26313E","#9AA7B7"};
   for(int i=0;i<keys.Length;i++)window.Resources[keys[i]]=Brush((dark?night:light)[i]);
   window.SetResourceReference(Control.BackgroundProperty,Base);
   window.SetResourceReference(Control.ForegroundProperty,Text);
  }
  static DynamicResourceExtension D(string key){return new DynamicResourceExtension(key);}
  static Binding Parent(string name){return new Binding(name){RelativeSource=new RelativeSource(RelativeSourceMode.TemplatedParent)};}
  static FrameworkElementFactory BorderTemplate(bool tab){
   var border=new FrameworkElementFactory(typeof(Border));
   border.Name="Chrome";
   border.SetValue(Border.CornerRadiusProperty,new CornerRadius(8));
   border.SetBinding(Border.BackgroundProperty,Parent("Background"));
   border.SetBinding(Border.BorderBrushProperty,Parent("BorderBrush"));
   border.SetBinding(Border.BorderThicknessProperty,Parent("BorderThickness"));
   border.SetBinding(Border.PaddingProperty,Parent("Padding"));
   var cp=new FrameworkElementFactory(typeof(ContentPresenter));
   if(tab)cp.SetValue(ContentPresenter.ContentSourceProperty,"Header");
   cp.SetValue(ContentPresenter.RecognizesAccessKeyProperty,true);
   cp.SetBinding(ContentPresenter.HorizontalAlignmentProperty,Parent("HorizontalContentAlignment"));
   cp.SetBinding(ContentPresenter.VerticalAlignmentProperty,Parent("VerticalContentAlignment"));
   border.AppendChild(cp);
   return border;
  }
  static void Trigger(ControlTemplate t,DependencyProperty p,object val,string brush,string foreground=null){
   var tr=new Trigger{Property=p,Value=val};
   if(brush!=null)tr.Setters.Add(new Setter(Control.BackgroundProperty,D(brush)));
   if(foreground!=null)tr.Setters.Add(new Setter(Control.ForegroundProperty,D(foreground)));
   t.Triggers.Add(tr);
  }
  internal static void Install(Window window,Button primary){
   var button=new Style(typeof(Button));
   button.Setters.Add(new Setter(Control.BackgroundProperty,D(Surface)));
   button.Setters.Add(new Setter(Control.ForegroundProperty,D(Text)));
   button.Setters.Add(new Setter(Control.BorderBrushProperty,D(Line)));
   button.Setters.Add(new Setter(Control.BorderThicknessProperty,new Thickness(1)));
   button.Setters.Add(new Setter(Control.PaddingProperty,new Thickness(14,8,14,8)));
   button.Setters.Add(new Setter(FrameworkElement.MinHeightProperty,38d));
   button.Setters.Add(new Setter(Control.HorizontalContentAlignmentProperty,HorizontalAlignment.Center));
   button.Setters.Add(new Setter(Control.VerticalContentAlignmentProperty,VerticalAlignment.Center));
   var bt=new ControlTemplate(typeof(Button)){VisualTree=BorderTemplate(false)};
   Trigger(bt,UIElement.IsMouseOverProperty,true,Hover);
   Trigger(bt,System.Windows.Controls.Primitives.ButtonBase.IsPressedProperty,true,Selected);
   var focus=new Trigger{Property=UIElement.IsKeyboardFocusedProperty,Value=true};
   focus.Setters.Add(new Setter(Control.BorderBrushProperty,D(Accent)));
   focus.Setters.Add(new Setter(Control.BorderThicknessProperty,new Thickness(2)));
   bt.Triggers.Add(focus);
   Trigger(bt,UIElement.IsEnabledProperty,false,Disabled,DisabledText);
   button.Setters.Add(new Setter(Control.TemplateProperty,bt));
   window.Resources[typeof(Button)]=button;
   if(primary!=null){var ps=new Style(typeof(Button),button);
    ps.Setters.Add(new Setter(Control.BackgroundProperty,D(Accent)));
    ps.Setters.Add(new Setter(Control.ForegroundProperty,D(OnAccent)));
    // Keep primary text legible on hovered/pressed background.
    foreach(var p in new[]{UIElement.IsMouseOverProperty,System.Windows.Controls.Primitives.ButtonBase.IsPressedProperty}){
     var tr=new Trigger{Property=p,Value=true};tr.Setters.Add(new Setter(Control.BackgroundProperty,D(Accent)));tr.Setters.Add(new Setter(Control.ForegroundProperty,D(OnAccent)));ps.Triggers.Add(tr);
    }
    var dis=new Trigger{Property=UIElement.IsEnabledProperty,Value=false};dis.Setters.Add(new Setter(Control.BackgroundProperty,D(Disabled)));dis.Setters.Add(new Setter(Control.ForegroundProperty,D(DisabledText)));ps.Triggers.Add(dis);
    primary.Style=ps;
   }
   var tab=new Style(typeof(TabItem));
   tab.Setters.Add(new Setter(Control.BackgroundProperty,D(Surface)));
   tab.Setters.Add(new Setter(Control.ForegroundProperty,D(Muted)));
   tab.Setters.Add(new Setter(Control.BorderBrushProperty,D(Surface)));
   tab.Setters.Add(new Setter(Control.BorderThicknessProperty,new Thickness(1)));
   tab.Setters.Add(new Setter(Control.PaddingProperty,new Thickness(10,3,12,3)));
   tab.Setters.Add(new Setter(FrameworkElement.MinHeightProperty,40d));
   tab.Setters.Add(new Setter(FrameworkElement.MinWidthProperty,148d));
   tab.Setters.Add(new Setter(FrameworkElement.MarginProperty,new Thickness(5,2,5,2)));
   tab.Setters.Add(new Setter(Control.HorizontalContentAlignmentProperty,HorizontalAlignment.Left));
   tab.Setters.Add(new Setter(Control.VerticalContentAlignmentProperty,VerticalAlignment.Center));
   var tt=new ControlTemplate(typeof(TabItem)){VisualTree=BorderTemplate(true)};
   Trigger(tt,UIElement.IsMouseOverProperty,true,Hover,Text);
   Trigger(tt,TabItem.IsSelectedProperty,true,Selected,Text);
   var tf=new Trigger{Property=UIElement.IsKeyboardFocusedProperty,Value=true};
   tf.Setters.Add(new Setter(Control.BorderBrushProperty,D(Accent)));tt.Triggers.Add(tf);
   tab.Setters.Add(new Setter(Control.TemplateProperty,tt));
   window.Resources[typeof(TabItem)]=tab;
  }
  internal static void SelfTest(Window w){
   Apply(w,false);
   var l=(SolidColorBrush)w.Resources[Base];
   Apply(w,true);
   var d=(SolidColorBrush)w.Resources[Base];
   if(l.Color==d.Color||!l.IsFrozen||!d.IsFrozen||!(w.Resources[typeof(Button)] is Style)||!(w.Resources[typeof(TabItem)] is Style))
    throw new Exception("Console theme regression");
   Apply(w,false);
  }
 }
}
