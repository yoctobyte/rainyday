// NOT's .NET Framework check (ticket 0119): a WinForms program, compiled in the VM by wine-mono's mcs (itself a .NET
// program) and run under ReactOS's mscoree. It writes what it saw to C:\apps\nethello.out and stays open: its window
// red (the colours apps-check looks for), a label and a button clicked from code.
using System;
using System.Drawing;
using System.IO;
using System.Windows.Forms;

class NetHello : Form
{
    Label label = new Label();
    Button button = new Button();
    int clicks;

    NetHello()
    {
        Text = "NOT .NET hello";
        BackColor = Color.FromArgb(255, 0, 0);
        ClientSize = new Size(320, 200);
        label.Text = "WinForms on NOT";
        label.Location = new Point(10, 10);
        label.AutoSize = true;
        button.Text = "Click";
        button.Location = new Point(10, 60);
        button.Click += (s, e) => clicks++;
        Controls.Add(label);
        Controls.Add(button);
        Shown += OnShown;
    }

    void OnShown(object s, EventArgs e)
    {
        button.PerformClick();
        var w = new StringWriter();
        w.WriteLine("nethello: runtime " + Environment.Version + ", 64-bit " + Environment.Is64BitProcess);
        w.WriteLine("nethello: handle " + (Handle != IntPtr.Zero) + ", visible " + Visible + ", clicks " + clicks);
        w.WriteLine("nethello: sum " + Sum(100));
        if (Handle != IntPtr.Zero && Visible && clicks == 1 && Sum(100) == 5050 && Environment.Is64BitProcess)
            w.WriteLine("nethello: ok");
        File.WriteAllText(@"C:\apps\nethello.out", w.ToString());
    }

    static int Sum(int n) { int t = 0; for (int i = 1; i <= n; i++) t += i; return t; }

    [STAThread]
    static void Main() { Application.EnableVisualStyles(); Application.Run(new NetHello()); }
}
