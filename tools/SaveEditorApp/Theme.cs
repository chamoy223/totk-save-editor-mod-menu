using System.Runtime.InteropServices;

namespace SaveEditorApp;

// Dark theme: colors, fonts and styled controls. WinForms has no dark mode of its own on .NET 8, so every control is
// colored here, and Windows' dark title bar and dark scrollbars are switched on per window.
static class Theme
{
    public static readonly Color Bg = Hex(0x0f1417), Panel = Hex(0x172026), Raised = Hex(0x1e2a31), Line = Hex(0x26333b),
        Input = Hex(0x0c1114), Text = Hex(0xe6eef2), Muted = Hex(0x8fa3ad), Accent = Hex(0x4fd1a5), AccentDark = Hex(0x06261b),
        Warn = Hex(0xf2b84b), Selection = Hex(0x1b3a30), Hover = Hex(0x223038);

    public static readonly Font Body = new("Segoe UI", 10f), Small = new("Segoe UI", 9f), Bold = new("Segoe UI Semibold", 10f),
        Title = new("Segoe UI Semibold", 17f), AppTitle = new("Segoe UI Semibold", 13f), Nav = new("Segoe UI", 10.5f);

    static Color Hex(int rgb) => Color.FromArgb(255, (rgb >> 16) & 255, (rgb >> 8) & 255, rgb & 255);

    [DllImport("dwmapi.dll")] static extern int DwmSetWindowAttribute(IntPtr hwnd, int attr, ref int value, int size);
    [DllImport("uxtheme.dll", CharSet = CharSet.Unicode)] static extern int SetWindowTheme(IntPtr hwnd, string? app, string? idList);

    public static void DarkTitleBar(Form f)
    {
        int on = 1;
        DwmSetWindowAttribute(f.Handle, 20, ref on, sizeof(int)); // DWMWA_USE_IMMERSIVE_DARK_MODE
    }

    // Dark scrollbars (and dark dropdown lists) for a control and its child scrollbars.
    public static void DarkScroll(Control c)
    {
        void Apply(Control x)
        {
            SetWindowTheme(x.Handle, x is ComboBox ? "DarkMode_CFD" : "DarkMode_Explorer", null);
            foreach (Control child in x.Controls) if (child is ScrollBar) Apply(child);
        }
        if (c.IsHandleCreated) Apply(c); else c.HandleCreated += (_, _) => Apply(c);
    }

    public static Button Button(string text, Action onClick, bool primary = false)
    {
        var b = new Button
        {
            Text = text, AutoSize = true, FlatStyle = FlatStyle.Flat, Cursor = Cursors.Hand,
            Font = primary ? Bold : Body, Padding = new Padding(10, 3, 10, 3), Margin = new Padding(0, 0, 8, 0),
            BackColor = primary ? Accent : Raised, ForeColor = primary ? AccentDark : Text, UseVisualStyleBackColor = false,
        };
        b.FlatAppearance.BorderColor = primary ? Accent : Line;
        b.FlatAppearance.MouseOverBackColor = primary ? ControlPaint.Light(Accent, 0.2f) : Hover;
        b.FlatAppearance.MouseDownBackColor = primary ? ControlPaint.Dark(Accent, 0.1f) : Line;
        b.EnabledChanged += (_, _) =>
        {
            b.BackColor = !b.Enabled ? Panel : primary ? Accent : Raised;
            b.FlatAppearance.BorderColor = !b.Enabled ? Line : primary ? Accent : Line;
        };
        b.Click += (_, _) => onClick();
        return b;
    }

    public static ComboBox Combo(bool editable = false) => Styled(new FlatCombo
    {
        DropDownStyle = editable ? ComboBoxStyle.DropDown : ComboBoxStyle.DropDownList, FlatStyle = FlatStyle.Flat,
        BackColor = Input, ForeColor = Text, Font = Body, MaxDropDownItems = 20,
    });

    public static NumericUpDown Number(decimal min, decimal max, decimal value, int width = 110) => new()
    {
        Minimum = min, Maximum = max, Value = Math.Clamp(value, min, max), Width = width, ThousandsSeparator = true,
        BackColor = Input, ForeColor = Text, BorderStyle = BorderStyle.FixedSingle, Font = Body,
    };

    public static Label Label(string text, Color? color = null, Font? font = null) =>
        new() { Text = text, AutoSize = true, ForeColor = color ?? Text, Font = font ?? Body, BackColor = Color.Transparent };

    static T Styled<T>(T c) where T : Control { DarkScroll(c); return c; }

    public static void Grid(DataGridView g)
    {
        g.BackgroundColor = Panel;
        g.GridColor = Line;
        g.BorderStyle = BorderStyle.None;
        g.CellBorderStyle = DataGridViewCellBorderStyle.SingleHorizontal;
        g.EnableHeadersVisualStyles = false;
        g.ColumnHeadersBorderStyle = DataGridViewHeaderBorderStyle.None;
        g.ColumnHeadersHeight = 36;
        g.ColumnHeadersHeightSizeMode = DataGridViewColumnHeadersHeightSizeMode.DisableResizing;
        var h = g.ColumnHeadersDefaultCellStyle;
        h.BackColor = Raised; h.ForeColor = Muted; h.Font = Small; h.SelectionBackColor = Raised; h.SelectionForeColor = Muted;
        h.Padding = new Padding(6, 0, 6, 0);
        var c = g.DefaultCellStyle;
        c.BackColor = Panel; c.ForeColor = Text; c.Font = Body; c.SelectionBackColor = Selection; c.SelectionForeColor = Text;
        c.Padding = new Padding(6, 0, 6, 0);
        g.AlternatingRowsDefaultCellStyle.BackColor = Hex(0x1a242a);
        g.RowTemplate.Height = 34;
        // Editors inside cells (text boxes and dropdowns) follow the theme too.
        g.EditingControlShowing += (_, e) =>
        {
            e.Control.BackColor = Input;
            e.Control.ForeColor = Text;
            if (e.Control is ComboBox cb) { cb.FlatStyle = FlatStyle.Flat; DarkScroll(cb); }
        };
        DarkScroll(g);
    }
}

// ComboBox with a dark border and dropdown arrow (the flat style still paints them light), drawn over the system frame.
sealed class FlatCombo : ComboBox
{
    protected override void WndProc(ref Message m)
    {
        base.WndProc(ref m);
        if (m.Msg != 0x000F) return; // WM_PAINT
        using var g = Graphics.FromHwnd(Handle);
        var r = ClientRectangle;
        int bw = SystemInformation.VerticalScrollBarWidth;
        var btn = new Rectangle(r.Right - bw - 1, r.Top + 1, bw, r.Height - 2);
        using (var bg = new SolidBrush(Theme.Input)) g.FillRectangle(bg, btn);
        g.SmoothingMode = System.Drawing.Drawing2D.SmoothingMode.AntiAlias;
        int cx = btn.X + btn.Width / 2, cy = btn.Y + btn.Height / 2;
        using (var pen = new Pen(Theme.Muted, 1.6f))
            g.DrawLines(pen, new[] { new Point(cx - 4, cy - 2), new Point(cx, cy + 2), new Point(cx + 4, cy - 2) });
        g.SmoothingMode = System.Drawing.Drawing2D.SmoothingMode.None;
        using var border = new Pen(Focused || ContainsFocus ? Theme.Accent : Theme.Line);
        g.DrawRectangle(border, 0, 0, r.Width - 1, r.Height - 1);
    }

    protected override void OnGotFocus(EventArgs e) { base.OnGotFocus(e); Invalidate(); }
    protected override void OnLostFocus(EventArgs e) { base.OnLostFocus(e); Invalidate(); }
}

// A card-like panel: raised background with a 1px border.
sealed class Card : Panel
{
    public Card()
    {
        BackColor = Theme.Panel;
        Padding = new Padding(18, 14, 18, 14);
        SetStyle(ControlStyles.AllPaintingInWmPaint | ControlStyles.OptimizedDoubleBuffer | ControlStyles.ResizeRedraw, true);
    }

    protected override void OnPaint(PaintEventArgs e)
    {
        base.OnPaint(e);
        using var pen = new Pen(Theme.Line);
        e.Graphics.DrawRectangle(pen, 0, 0, Width - 1, Height - 1);
    }
}
