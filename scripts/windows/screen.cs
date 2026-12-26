using System; using System.Linq; using System.Runtime.InteropServices;
// The pixels of the main display, as somebody in front of it sees them. See screen.ps1.
public static class Pixels {
  [DllImport("user32")] static extern int GetSystemMetrics(int what);
  [DllImport("user32")] static extern IntPtr GetDC(IntPtr window);
  [DllImport("user32")] static extern int ReleaseDC(IntPtr window, IntPtr dc);
  [DllImport("gdi32")] static extern IntPtr CreateCompatibleDC(IntPtr dc);
  [DllImport("gdi32")] static extern IntPtr CreateDIBSection(IntPtr dc, ref Header h, uint use, out IntPtr bits, IntPtr section, uint at);
  [DllImport("gdi32")] static extern IntPtr SelectObject(IntPtr dc, IntPtr what);
  [DllImport("gdi32")] static extern bool BitBlt(IntPtr to, int x, int y, int w, int h, IntPtr from, int fx, int fy, uint how);
  [DllImport("gdi32")] static extern bool DeleteDC(IntPtr dc);
  [DllImport("gdi32")] static extern bool DeleteObject(IntPtr what);
  [StructLayout(LayoutKind.Sequential)] struct Header { public int size, width, height; public short planes, depth; public int compression, bytes, dpiX, dpiY, used, important; }
  // One 0xRRGGBB for each pixel.
  public static int[] Read() {
    int w = GetSystemMetrics(0), h = GetSystemMetrics(1); IntPtr bits;
    var head = new Header { size = 40, width = w, height = -h, planes = 1, depth = 32 };
    IntPtr screen = GetDC(IntPtr.Zero), dc = CreateCompatibleDC(screen), map = CreateDIBSection(screen, ref head, 0, out bits, IntPtr.Zero, 0), old = SelectObject(dc, map);
    bool ok = BitBlt(dc, 0, 0, w, h, screen, 0, 0, 0x00CC0020);
    var all = new int[w * h];
    if (ok) Marshal.Copy(bits, all, 0, all.Length);
    SelectObject(dc, old); DeleteObject(map); DeleteDC(dc); ReleaseDC(IntPtr.Zero, screen);
    if (!ok) throw new Exception("the screen cannot be read");
    for (int i = 0; i < all.Length; i++) all[i] &= 0xFFFFFF;
    return all;
  }
  // The percentage with this color, whose parts are 0 or 255. Not to the last bit: a video and a JPEG change it a little.
  public static double Share(int[] all, int color) {
    int n = 0;
    foreach (int p in all) if (Is(p >> 16, color >> 16) && Is(p >> 8 & 255, color >> 8 & 255) && Is(p & 255, color & 255)) n++;
    return 100.0 * n / all.Length;
  }
  static bool Is(int part, int wanted) { return wanted > 0 ? part > 190 : part < 60; }
  // The colors that there are most of.
  public static string Most(int[] all) {
    return string.Join(", ", all.GroupBy(p => p).OrderByDescending(g => g.Count()).Take(3).Select(g => string.Format("{0:0} % of #{1:X6}", 100.0 * g.Count() / all.Length, g.Key)));
  }
}
