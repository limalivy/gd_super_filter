using System;
using System.Runtime.InteropServices;
using System.Windows;
using System.Windows.Interop;

namespace GDSuperFilter.App.Helpers;

/// <summary>
/// 启用 Windows 10/11 原生暗色标题栏（消除顶部刺眼白栏）。
/// </summary>
public static class DarkTitleBar
{
    private const int DwmwaUseImmersiveDarkMode = 20;
    private const int DwmwaCaptionColor = 35;

    [DllImport("dwmapi.dll")]
    private static extern int DwmSetWindowAttribute(IntPtr hwnd, int attr, ref int attrValue, int attrSize);

    public static void Enable(Window window)
    {
        window.SourceInitialized += (_, _) =>
        {
            try
            {
                IntPtr hwnd = new WindowInteropHelper(window).Handle;
                if (hwnd == IntPtr.Zero) return;
                int dark = 1;
                DwmSetWindowAttribute(hwnd, DwmwaUseImmersiveDarkMode, ref dark, sizeof(int));
                // Win11 标题栏底色与主工具栏对齐 (#171B22 -> COLORREF BGR = 0x00221B17)
                int captionColor = 0x00221B17;
                DwmSetWindowAttribute(hwnd, DwmwaCaptionColor, ref captionColor, sizeof(int));
            }
            catch { }
        };
    }
}
