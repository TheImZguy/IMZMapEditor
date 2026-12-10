using System; using System.Drawing; using System.Drawing.Imaging; using System.Drawing.Drawing2D; using System.Runtime.InteropServices;
public static class ImgTool {
  public static Bitmap Load(string p) { using (var b = new Bitmap(p)) return new Bitmap(b); }
  static int[] Get(Bitmap b) { var d = b.LockBits(new Rectangle(0,0,b.Width,b.Height), ImageLockMode.ReadOnly, PixelFormat.Format32bppArgb);
    var a = new int[b.Width*b.Height]; Marshal.Copy(d.Scan0, a, 0, a.Length); b.UnlockBits(d); return a; }
  static Bitmap Put(int[] a, int w, int h) { var b = new Bitmap(w, h, PixelFormat.Format32bppArgb);
    var d = b.LockBits(new Rectangle(0,0,w,h), ImageLockMode.WriteOnly, PixelFormat.Format32bppArgb); Marshal.Copy(a, 0, d.Scan0, a.Length); b.UnlockBits(d); return b; }
  static int Sum(int c) { return ((c>>16)&255) + ((c>>8)&255) + (c&255); }
  static int Add(int c, int m, double k) { int r=Math.Min(255,((c>>16)&255)+(int)(k*((m>>16)&255))), g=Math.Min(255,((c>>8)&255)+(int)(k*((m>>8)&255))), bl=Math.Min(255,(c&255)+(int)(k*(m&255))); return unchecked((int)0xFF000000)|(r<<16)|(g<<8)|bl; }
  // brightness of rows y0..y1 at columns x0..x1 (to find the window title bar and the taskbar)
  public static string Rows(string path, int x0, int x1, int y0, int y1) { var b = Load(path); var a = Get(b); var sb = new System.Text.StringBuilder();
    for (int y=y0;y<y1;y++){ long s=0; for(int x=x0;x<x1;x++) s+=Sum(a[y*b.Width+x]); sb.AppendFormat("{0}:{1} ", y, s/(3*(x1-x0))); } return sb.ToString(); }
  // Fill the black strips beside the game picture (x < gx0, x >= gx1) with the picture mirrored; overlay pixels drawn over
  // the strips (menu, status) keep their colour plus the share of the scene their see-through background would show.
  static void FillStrips(int[] a, int w, int h, int gx0, int gx1, double kL, double kR) {
    for (int y=0;y<h;y++) {
      for (int x=0;x<gx0;x++){ int m=a[y*w+Math.Min(w-1,2*gx0-1-x)]; int c=a[y*w+x]; a[y*w+x] = Sum(c)<15 ? m : Add(c,m,kL); }
      for (int x=gx1;x<w;x++){ int m=a[y*w+Math.Max(0,2*gx1-1-x)]; int c=a[y*w+x]; a[y*w+x] = Sum(c)<15 ? m : Add(c,m,kR); } } }
  static Bitmap Scale(Bitmap s, int w, int h) { var o = new Bitmap(w, h, PixelFormat.Format32bppArgb);
    using (var g = Graphics.FromImage(o)) { g.InterpolationMode = InterpolationMode.HighQualityBicubic; g.PixelOffsetMode = PixelOffsetMode.HighQuality;
      using (var ia = new ImageAttributes()) { ia.SetWrapMode(WrapMode.TileFlipXY); g.DrawImage(s, new Rectangle(0,0,w,h), 0,0,s.Width,s.Height, GraphicsUnit.Pixel, ia); } } return o; }
  // screenshot -> 1920x1080: strips filled, cropped to (cx0,cy0)-(cx1,cy1), scaled to 1920 wide, rows mirrored to make 1080
  public static void Gallery(string inp, string outp, int gx0, int gx1, int cx0, int cx1, int cy0, int cy1) {
    var b = Load(inp); int W=b.Width, H=b.Height; var a = Get(b);
    // fill strips only inside the crop's rows
    int cw=cx1-cx0, ch=cy1-cy0; var c = new int[cw*ch];
    for (int y=0;y<ch;y++) Array.Copy(a, (y+cy0)*W+cx0, c, y*cw, cw);
    FillStrips(c, cw, ch, gx0-cx0, gx1-cx0, 0.10, 0.25);
    var cb = Put(c, cw, ch);
    int sh = (int)Math.Round(ch*1920.0/cw); var s = Scale(cb, 1920, sh); var sa = Get(s);
    var o = new int[1920*1080]; int top = (1080-sh)/2;
    for (int y=0;y<1080;y++){ int sy=y-top; if (sy<0) sy=-sy-1; if (sy>=sh) sy=2*sh-1-sy; sy=Math.Max(0,Math.Min(sh-1,sy)); Array.Copy(sa, sy*1920, o, y*1920, 1920); }
    Put(o,1920,1080).Save(outp, ImageFormat.Png); }
  // banner: the shot blurred and darkened, the icon, the name and a line under it
  public static void Banner(string inp, string icon, string outp) {
    var src = Load(inp); var small = Scale(src, 1920/12, 1080/12); var bg = Scale(small, 1920, 1080);
    using (var g = Graphics.FromImage(bg)) {
      g.SmoothingMode = SmoothingMode.AntiAlias; g.TextRenderingHint = System.Drawing.Text.TextRenderingHint.AntiAliasGridFit; g.InterpolationMode = InterpolationMode.HighQualityBicubic;
      using (var dark = new SolidBrush(Color.FromArgb(150, 6, 10, 14))) g.FillRectangle(dark, 0, 0, 1920, 1080);
      using (var vg = new LinearGradientBrush(new Rectangle(0,0,1920,1080), Color.FromArgb(0,0,0,0), Color.FromArgb(150,0,0,0), 90f)) g.FillRectangle(vg, 0, 0, 1920, 1080);
      var ic = Load(icon); g.DrawImage(ic, new Rectangle(960-150, 250, 300, 300));
      var teal = Color.FromArgb(255, 30, 200, 180);
      var fmt = new StringFormat { Alignment = StringAlignment.Center };
      using (var f = new Font("Segoe UI Black", 112, FontStyle.Bold, GraphicsUnit.Pixel)) {
        using (var sh = new SolidBrush(Color.FromArgb(160,0,0,0))) g.DrawString("IMZ MAP EDITOR", f, sh, new RectangleF(4, 574, 1920, 150), fmt);
        using (var br = new SolidBrush(Color.White)) g.DrawString("IMZ MAP EDITOR", f, br, new RectangleF(0, 570, 1920, 150), fmt); }
      using (var f2 = new Font("Segoe UI Semibold", 40, FontStyle.Regular, GraphicsUnit.Pixel))
      using (var br = new SolidBrush(teal)) g.DrawString("Build anything in GTA VI", f2, br, new RectangleF(0, 712, 1920, 60), fmt);
      string[] pills = { "15,000+ props", "Free camera", "Keyboard, mouse & controller", "Save & autoload maps" };
      using (var f3 = new Font("Segoe UI Semibold", 26, FontStyle.Regular, GraphicsUnit.Pixel)) {
        float[] ws = new float[pills.Length]; float total = 0, gap = 22, pad = 26;
        for (int i=0;i<pills.Length;i++){ ws[i] = g.MeasureString(pills[i], f3).Width + 2*pad; total += ws[i]; } total += gap*(pills.Length-1);
        float x = 960 - total/2, y = 800;
        for (int i=0;i<pills.Length;i++) {
          var r = new RectangleF(x, y, ws[i], 52); var path = new GraphicsPath(); float rr = 26;
          path.AddArc(r.X, r.Y, rr*2, rr*2, 90, 180); path.AddArc(r.Right-rr*2, r.Y, rr*2, rr*2, 270, 180); path.CloseFigure();
          using (var pb = new SolidBrush(Color.FromArgb(200, 11, 15, 20))) g.FillPath(pb, path);
          using (var pp = new Pen(Color.FromArgb(220, 30, 200, 180), 2)) g.DrawPath(pp, path);
          using (var tb = new SolidBrush(Color.FromArgb(255, 238, 242, 245))) g.DrawString(pills[i], f3, tb, new RectangleF(r.X, r.Y + 8, r.Width, 44), fmt);
          x += ws[i] + gap; } } }
    bg.Save(outp, ImageFormat.Png); }

  // Crop to the game picture only (no black strips) at 16:9, and move the editor's menu (one box, x kX..kX+kW) and the
  // status lines (boxes right-aligned at one edge) in by the pixels they hung over the strips. gx0..gx1 and top..bottom
  // are the game picture's columns and rows (end exclusive).
  public static string Compose(string inp, string outp, int gx0, int gx1, int top, int bottom) {
    var b = Load(inp); int W=b.Width; var A = Get(b); var B = (int[])A.Clone(); var log = new System.Text.StringBuilder();
    int H = bottom-top; int CW = (int)Math.Round(H*16.0/9); int cx0 = gx0 + Math.Max(1, ((gx1-gx0)-CW)/2); int cx1 = cx0 + CW;
    if (cx1 > gx1-1) { cx1 = gx1-1; cx0 = cx1-CW; }
    // status: right edge from the strip, lines 24 px apart from 3% down
    int y1 = top + (int)Math.Round(0.03*H) + 11, sr = -1;
    for (int x=W-1; x>=gx1; x--) if (Sum(A[y1*W+x])>=20) { sr = x+1; break; }
    int clientW = sr>0 ? (int)Math.Round(sr/0.985) : W;
    log.AppendFormat("crop {0}..{1} x {2}..{3}; status right {4}; client width {5}\n", cx0, cx1, top, bottom, sr, clientW);
    if (sr > cx1) {
      int dx = cx1 - sr;
      // boxes: runs of rows where the strip under the panel isn't black
      var runs = new System.Collections.Generic.List<int[]>(); int rs = -1;
      for (int y=top; y<top+(bottom-top)/3; y++) {
        bool on = false; for (int x=gx1+1; x<sr; x++) if (Sum(A[y*W+x]) >= 10) { on = true; break; }
        if (on && rs < 0) rs = y; if (!on && rs >= 0) { if (y-rs >= 8) runs.Add(new[]{rs, y}); rs = -1; } }
      int hmin = int.MaxValue; foreach (var r in runs) hmin = Math.Min(hmin, r[1]-r[0]);
      var boxes = new System.Collections.Generic.List<int[]>();
      foreach (var r in runs) { int h = r[1]-r[0], n = Math.Max(1, (int)Math.Round((h+2.0)/(hmin+2.0)));
        for (int k=0;k<n;k++) boxes.Add(new[]{ r[0] + (int)Math.Round(k*(h+2.0)/n), r[0] + (int)Math.Round((k+1)*(h+2.0)/n) - 2 }); }
      foreach (var r in boxes) {
        int ly0 = r[0], ly1 = r[1], h = ly1-ly0; double sc = h/22.0;
        int left = sr, lastText = -1, gapRun = 0;
        for (int x=sr-1; x>gx0 && gapRun < 45*sc; x--) {
          bool txt = false; for (int y=ly0+(int)(0.15*h); y<ly0+(int)(0.85*h); y++) if (Sum(A[y*W+x]) > 500) { txt = true; break; }
          if (txt) { lastText = x; gapRun = 0; } else gapRun++; }
        if (lastText > 0) left = lastText - (int)Math.Round(10*sc);
        for (int y=ly0-1;y<=ly1+1;y++) for (int x=left;x<sr;x++) B[y*W+x+dx]=A[y*W+x];
        log.AppendFormat("status box rows {0}..{1} cols {2}..{3} moved {4}\n", ly0, ly1, left, sr, dx);
      } }
    // menu: rows where the strip beside it isn't black; left edge from that row; width 25% of the client
    int probe = gx0-4, mt=-1, mb=-1;
    for (int y=top;y<bottom;y++) if (Sum(A[y*W+probe])>=20) { if (mt<0) mt=y; mb=y; }
    if (mt >= 0) {
      int my = mt+40, ml = gx0; for (int x=0;x<gx0;x++) if (Sum(A[my*W+x])>=20) { ml=x; break; }
      int mr = ml + (int)Math.Round(0.25*clientW); int dx = cx0 - ml;
      for (int y=mt;y<=mb;y++) for (int x=mr;x>=ml;x--) B[y*W+x+dx]=A[y*W+x];
      log.AppendFormat("menu rows {0}..{1} cols {2}..{3} moved {4}\n", mt, mb, ml, mr, dx); }
    var c = new int[CW*H]; for (int y=0;y<H;y++) Array.Copy(B, (y+top)*W+cx0, c, y*CW, CW);
    Scale(Put(c, CW, H), 1920, 1080).Save(outp, ImageFormat.Png); return log.ToString(); }
}
