namespace SaveEditorApp;

sealed class MainForm : Form
{
    readonly SaveStore store = new();
    readonly ComboBox slotBox = Theme.Combo();
    readonly ComboBox langBox = Theme.Combo();
    readonly Button saveBtn, folderBtn, updateBtn, playBtn;
    readonly Label appTitleLabel, subtitleLabel, slotLabel, bannerText, warnLabel;
    readonly Panel gameBanner = new();  // shown while totk.exe runs (saving is refused then)
    readonly Label status = Theme.Label("", Theme.Muted, Theme.Small);
    string? emptyKey;
    object[] emptyArgs = Array.Empty<object>();
    readonly ListBox nav = new()
    {
        Dock = DockStyle.Fill, BorderStyle = BorderStyle.None, DrawMode = DrawMode.OwnerDrawFixed, ItemHeight = 44,
        BackColor = Theme.Panel, ForeColor = Theme.Text, IntegralHeight = false,
    };
    readonly Label pageTitle = new() { Dock = DockStyle.Top, Height = 48, Font = Theme.Title, ForeColor = Theme.Text };
    readonly Panel host = new() { Dock = DockStyle.Fill, BackColor = Theme.Bg };

    // A sidebar entry: title, a short count shown on the right, and how to build its content.
    record Page(string Key, string Title, Func<string> Badge, Action<Panel> Build);
    readonly List<Page> pages = new();
    Page? current;

    SaveFile? save;
    SaveStore.Slot? slot;
    bool dirty, switching, gameWasRunning;
    int shownSlot = -1;

    // Closes the open save (no slot selected, picker disabled) while the game runs; changes not yet saved are dropped,
    // since the game would overwrite the slot anyway. The game-watch timer reopens the newest save when it closes.
    void UnloadSave(string why)
    {
        switching = true;
        slotBox.SelectedIndex = -1;
        switching = false;
        slotBox.Enabled = false;
        save = null; slot = null; shownSlot = -1; current = null;
        pages.Clear(); nav.Items.Clear();
        SetDirty(false);
        Empty("{0}, so no save is open. Close the game and its newest save opens here.", I18n.T(why));
        pageTitle.Text = "";
        status.Text = I18n.Tf("{0}: save closed", I18n.T(why));
    }

    record SlotItem(SaveStore.Slot Slot, bool Newest)
    {
        public override string ToString() => $"{Slot.Label}  ·  {Slot.Modified:MMM d, h:mm tt}{(Newest ? "  " + I18n.T("(newest)") : "")}";
    }

    public MainForm()
    {
        Text = I18n.T("TotK Save Editor");
        Font = Theme.Body;
        BackColor = Theme.Bg;
        ForeColor = Theme.Text;
        Size = new Size(1280, 840);
        MinimumSize = new Size(980, 600);
        StartPosition = FormStartPosition.CenterScreen;
        try { Icon = Icon.ExtractAssociatedIcon(Application.ExecutablePath); } catch { }
        saveBtn = Theme.Button(I18n.T("Save changes"), SaveNow, primary: true);
        saveBtn.Enabled = false;
        folderBtn = Theme.Button(I18n.T("Change folder…"), PickFolder);
        updateBtn = Theme.Button(I18n.T("Check for updates"), CheckUpdates);
        playBtn = Theme.Button(I18n.T("▶  Play with mod menu"), PlayWithMenu);

        // Header: app name on the left; slot picker, folder, language and save on the right.
        var header = new TableLayoutPanel { Dock = DockStyle.Top, Height = 72, BackColor = Theme.Panel, ColumnCount = 3, Padding = new Padding(20, 0, 16, 0) };
        header.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
        header.ColumnStyles.Add(new ColumnStyle(SizeType.Percent, 100));
        header.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
        var titles = new FlowLayoutPanel { FlowDirection = FlowDirection.TopDown, AutoSize = true, Anchor = AnchorStyles.Left, WrapContents = false };
        appTitleLabel = Theme.Label(I18n.T("TotK Save Editor"), Theme.Text, Theme.AppTitle);
        subtitleLabel = Theme.Label(I18n.T("Tears of the Kingdom · v1.4.3 saves"), Theme.Muted, Theme.Small);
        titles.Controls.Add(appTitleLabel);
        titles.Controls.Add(subtitleLabel);
        var right = new FlowLayoutPanel { AutoSize = true, Anchor = AnchorStyles.Right, WrapContents = false };
        slotBox.Width = 280;
        slotBox.Margin = new Padding(0, 4, 10, 0);
        slotLabel = Theme.Label(I18n.T("Save slot"), Theme.Muted, Theme.Small);
        slotLabel.Margin = new Padding(0, 8, 8, 0);
        langBox.Width = 116;
        langBox.Margin = new Padding(0, 4, 8, 0);
        foreach (var l in I18n.Languages) langBox.Items.Add(l);
        langBox.DisplayMember = nameof(I18n.LangInfo.Name);
        langBox.SelectedIndex = Math.Max(0, I18n.Languages.FindIndex(l => l.Code.Equals(I18n.CurrentCode, StringComparison.OrdinalIgnoreCase)));
        langBox.SelectedIndexChanged += (_, _) =>
        {
            if (switching || langBox.SelectedItem is not I18n.LangInfo li) return;
            if (li.Code == I18n.CurrentCode) return;
            I18n.SetLang(li.Code);
            ApplyLanguage();
        };
        right.Controls.AddRange(new Control[] { slotLabel, slotBox, folderBtn, saveBtn, updateBtn, playBtn, langBox });
        header.Controls.Add(titles, 0, 0);
        header.Controls.Add(right, 2, 0);

        var footer = new Panel { Dock = DockStyle.Bottom, Height = 32, BackColor = Theme.Panel, Padding = new Padding(20, 0, 20, 0) };
        status.Text = I18n.T("No save loaded");
        status.Dock = DockStyle.Left; status.AutoSize = false; status.Width = 700; status.TextAlign = ContentAlignment.MiddleLeft;
        warnLabel = Theme.Label(I18n.T("Close the game before saving: it overwrites the save when it saves."), Theme.Warn, Theme.Small);
        warnLabel.Dock = DockStyle.Right; warnLabel.AutoSize = false; warnLabel.Width = 480; warnLabel.TextAlign = ContentAlignment.MiddleRight;
        footer.Controls.Add(status);
        footer.Controls.Add(warnLabel);

        var sidebar = new Panel { Dock = DockStyle.Left, Width = 230, BackColor = Theme.Panel, Padding = new Padding(0, 12, 0, 0) };
        sidebar.Controls.Add(nav);
        Theme.DarkScroll(nav);

        var content = new Panel { Dock = DockStyle.Fill, BackColor = Theme.Bg, Padding = new Padding(28, 16, 28, 20) };
        content.Controls.Add(host);
        content.Controls.Add(pageTitle);

        Controls.Add(content);
        Controls.Add(Line(DockStyle.Left));
        Controls.Add(sidebar);
        Controls.Add(Line(DockStyle.Bottom));
        Controls.Add(footer);
        // While the game runs: a banner under the header, and Save stays greyed out (2026-11-09: a user edited rupees
        // with the game open; Save only showed an error box, and the game's next save overwrote the slot anyway).
        gameBanner.Dock = DockStyle.Top;
        gameBanner.Height = 36;
        gameBanner.BackColor = Color.FromArgb(58, 46, 16);
        gameBanner.Padding = new Padding(20, 0, 20, 0);
        bannerText = Theme.Label(I18n.T("The game is running. Changes here can't be saved until you close it (the game overwrites " +
            "the save when it saves). For live changes use the mod menu in-game: Rupees, Items, Gear…"), Theme.Warn, Theme.Small);
        bannerText.Dock = DockStyle.Fill; bannerText.AutoSize = false; bannerText.TextAlign = ContentAlignment.MiddleLeft;
        gameBanner.Controls.Add(bannerText);
        gameBanner.Visible = SaveStore.GameRunning();
        Controls.Add(gameBanner);
        Controls.Add(Line(DockStyle.Top));
        Controls.Add(header);
        var gameWatch = new System.Windows.Forms.Timer { Interval = 1500 };
        gameWatch.Tick += (_, _) =>
        {
            bool running = SaveStore.GameRunning();
            if (gameBanner.Visible != running) gameBanner.Visible = running;
            saveBtn.Enabled = dirty && !running;
            // User (2026-11-09): "when starting the game the save editor deselects whatever save its attached to".
            // While the game runs no save is open here (the game changes and overwrites them), and when it closes the
            // list is re-read and the newest save (the game's last) opens fresh.
            if (running != gameWasRunning)
            {
                gameWasRunning = running;
                if (running) UnloadSave("The game started");
                else { slotBox.Enabled = true; LoadSlots(); status.Text = I18n.T("The game closed: opened its newest save"); }
            }
        };
        gameWatch.Start();

        nav.DrawItem += DrawNav;
        nav.SelectedIndexChanged += (_, _) => { if (nav.SelectedIndex >= 0) ShowPage(pages[nav.SelectedIndex]); };
        slotBox.SelectedIndexChanged += (_, _) => SlotChanged();
        Empty("Looking for your saves…");

        HandleCreated += (_, _) => Theme.DarkTitleBar(this);
        Load += (_, _) =>
        {
            store.FindRoot();
            LoadSlots();
            gameWasRunning = SaveStore.GameRunning();
            if (gameWasRunning) UnloadSave("The game is running");
            if (GameData.Missing != null) Info(GameData.Missing);  // setup.bat not run yet
        };
        FormClosing += (_, e) => { if (dirty && !Confirm(I18n.T("You have unsaved changes. Close anyway?"))) e.Cancel = true; };
    }

    void ApplyLanguage()
    {
        Text = I18n.T("TotK Save Editor");
        appTitleLabel.Text = I18n.T("TotK Save Editor");
        subtitleLabel.Text = I18n.T("Tears of the Kingdom · v1.4.3 saves");
        slotLabel.Text = I18n.T("Save slot");
        folderBtn.Text = I18n.T("Change folder…");
        saveBtn.Text = I18n.T("Save changes");
        updateBtn.Text = I18n.T("Check for updates");
        playBtn.Text = I18n.T("▶  Play with mod menu");
        warnLabel.Text = I18n.T("Close the game before saving: it overwrites the save when it saves.");
        bannerText.Text = I18n.T("The game is running. Changes here can't be saved until you close it (the game overwrites " +
            "the save when it saves). For live changes use the mod menu in-game: Rupees, Items, Gear…");
        if (slotBox.Items.Count > 0)
        {
            switching = true;
            int idx = slotBox.SelectedIndex;
            var items = slotBox.Items.Cast<object>().ToArray();
            slotBox.Items.Clear();
            slotBox.Items.AddRange(items);
            slotBox.SelectedIndex = idx;
            switching = false;
        }
        if (save != null) BuildPages();
        else if (emptyKey != null) Empty(emptyKey, emptyArgs);
    }

    static Panel Line(DockStyle dock) => new() { Dock = dock, BackColor = Theme.Line, Width = 1, Height = 1 };

    void Empty(string key, params object[] args)
    {
        emptyKey = key;
        emptyArgs = args;
        pageTitle.Text = "";
        host.Controls.Clear();
        var l = Theme.Label(args.Length > 0 ? I18n.Tf(key, args) : I18n.T(key), Theme.Muted);
        l.Location = new Point(4, 8);
        host.Controls.Add(l);
    }

    // ---------- Sidebar ----------
    void DrawNav(object? sender, DrawItemEventArgs e)
    {
        if (e.Index < 0 || e.Index >= pages.Count) return;
        var g = e.Graphics;
        var p = pages[e.Index];
        bool sel = e.Index == nav.SelectedIndex;
        var r = e.Bounds;
        using (var bg = new SolidBrush(sel ? Theme.Raised : Theme.Panel)) g.FillRectangle(bg, r);
        if (sel) using (var bar = new SolidBrush(Theme.Accent)) g.FillRectangle(bar, r.X, r.Y + 8, 4, r.Height - 16);
        var textRect = new Rectangle(r.X + 24, r.Y, r.Width - 100, r.Height);
        TextRenderer.DrawText(g, p.Title, sel ? Theme.Bold : Theme.Nav, textRect, sel ? Theme.Text : Theme.Muted,
            TextFormatFlags.VerticalCenter | TextFormatFlags.Left | TextFormatFlags.EndEllipsis);
        var badge = p.Badge();
        if (badge != "")
            TextRenderer.DrawText(g, badge, Theme.Small, new Rectangle(r.Right - 90, r.Y, 74, r.Height), sel ? Theme.Accent : Theme.Muted,
                TextFormatFlags.VerticalCenter | TextFormatFlags.Right);
    }

    void BuildPages()
    {
        var keep = current?.Key;
        pages.Clear();
        var s = save!;
        pages.Add(new("Player", I18n.T("Player"), () => "", PlayerPage));
        if (Inventory.HasTowers(s))
            pages.Add(new("Towers", I18n.T("Skyview Towers"), () => $"{Enumerable.Range(1, 15).Count(n => Inventory.TowerOn(s, n))}/15", TowersPage));
        foreach (var p in new[] { "Material", "SpecialParts", "KeyItem", "Arrow", "Food" })
        {
            var items = Inventory.Items(s, p);
            if (items != null && (items.Count > 0 || GameData.Catalog.ContainsKey(p) || p == "KeyItem"))
                pages.Add(new(p, I18n.T(Inventory.Titles[p]), () => Inventory.Items(s, p)!.Count.ToString(), h => StackPage(h, p)));
        }
        foreach (var p in Inventory.GearPouches)
            if (Inventory.Items(s, p) != null)
                pages.Add(new(p, I18n.T(Inventory.Titles[p]), () => $"{Inventory.Items(s, p)!.Count}/{Inventory.Capacity(s, p)}", h => GearPage(h, p)));
        if (Inventory.Items(s, "Armor") != null)
            pages.Add(new("Armor", I18n.T("Armor"), () => Inventory.Items(s, "Armor")!.Count.ToString(), ArmorPage));

        nav.BeginUpdate();
        nav.Items.Clear();
        foreach (var p in pages) nav.Items.Add(p.Title);
        nav.EndUpdate();
        int i = pages.FindIndex(p => p.Key == keep);
        nav.SelectedIndex = i >= 0 ? i : 0; // Items.Clear reset it to -1, so this always shows the page
    }

    void ShowPage(Page p)
    {
        current = p;
        pageTitle.Text = p.Title;
        host.SuspendLayout();
        foreach (Control c in host.Controls.Cast<Control>().ToList()) c.Dispose();
        host.Controls.Clear();
        p.Build(host);
        host.ResumeLayout();
        nav.Invalidate();
    }

    // Rebuilds the shown page after the current event finishes (grids can't be rebuilt from inside their own events).
    void Refresh(Panel _) => BeginInvoke(() => { if (current != null) ShowPage(current); });

    // ---------- Slots, loading and saving ----------
    void LoadSlots()
    {
        slotBox.Items.Clear();
        shownSlot = -1;
        var slots = store.Slots();
        for (int i = 0; i < slots.Count; i++) slotBox.Items.Add(new SlotItem(slots[i], i == 0));
        if (slots.Count == 0)
        {
            pages.Clear(); nav.Items.Clear(); save = null;
            Empty(@"No saves found. Click ""Change folder…"" and pick totk\profile\save\<long id> (the folder with slot_00, slot_01…).");
            status.Text = I18n.T("No saves found");
            return;
        }
        slotBox.SelectedIndex = 0;
    }

    void SlotChanged()
    {
        if (switching || slotBox.SelectedIndex == shownSlot) return;
        if (dirty && !Confirm(I18n.T("Discard unsaved changes?")))
        {
            switching = true; slotBox.SelectedIndex = shownSlot; switching = false;
            return;
        }
        var item = (SlotItem)slotBox.SelectedItem!;
        try
        {
            save = new SaveFile(SaveStore.Read(item.Slot));
            slot = item.Slot;
            shownSlot = slotBox.SelectedIndex;
            SetDirty(false);
            status.Text = I18n.Tf("Loaded {0}", slot.Label);
            BuildPages();
        }
        catch (Exception ex) { Error(I18n.Tf("Couldn't open the save: {0}", ex.Message)); }
    }

    void CheckUpdates()
    {
        using var f = new UpdateCheckForm();
        f.ShowDialog(this);
    }

    void PlayWithMenu()
    {
        if (dirty)
        {
            var a = MessageBox.Show(this, I18n.T("Save your changes before starting the game?"), Text, MessageBoxButtons.YesNoCancel, MessageBoxIcon.Question);
            if (a == DialogResult.Cancel) return;
            if (a == DialogResult.Yes) { SaveNow(); if (dirty) return; }
        }
        var err = SaveStore.StartWithModMenu();
        if (err != null) { Error(err); return; }
        gameWasRunning = true;
        UnloadSave("The game started");
        status.Text = I18n.T("Game started with the mod menu: hold crouch or press Insert in-game to open it");
    }

    void PickFolder()
    {
        if (dirty && !Confirm(I18n.T("Discard unsaved changes?"))) return;
        using var dlg = new FolderBrowserDialog { Description = I18n.T(@"Pick totk\profile\save\<long id> (the folder that contains slot_00, slot_01…)"), UseDescriptionForTitle = true };
        if (store.Root != null) dlg.InitialDirectory = store.Root;
        if (dlg.ShowDialog(this) != DialogResult.OK) return;
        if (!store.SetRoot(dlg.SelectedPath)) { Error(I18n.T("That folder has no slot_XX folders with a progress.sav.")); return; }
        SetDirty(false);
        LoadSlots();
    }

    void SaveNow()
    {
        if (save == null || slot == null) return;
        if (SaveStore.GameRunning()) { Error(I18n.T("The game is running. Close it first: it overwrites the save when it saves.")); return; }
        // The game continues from its newest save. If it saved to another slot after this one was loaded (e.g. while
        // the editor was open), changes here only show when this slot is loaded from the game's Load menu.
        var newer = store.Slots().FirstOrDefault(s => s.Path != slot.Path && s.Modified > slot.Modified);
        if (newer != null && !Confirm(I18n.Tf("The game has a newer save: {0} ({1}). It will continue from " +
                "that one, so these changes to {2} only show if you load {2} from the game's Load menu.\n\n" +
                "Save to {2} anyway? (To edit the newest save instead, pick {0} at the top; unsaved changes here are lost.)",
                newer.Label, newer.Modified.ToString("MMM d, h:mm tt"), slot.Label)))
            return;
        try
        {
            var backup = SaveStore.Write(slot, save.Bytes);
            SetDirty(false);
            status.Text = I18n.Tf("Saved. Backup: {0}", backup);
        }
        catch (Exception ex) { Error(I18n.Tf("Save failed: {0}", ex.Message)); }
    }

    void SetDirty(bool d)
    {
        dirty = d;
        saveBtn.Enabled = d && !SaveStore.GameRunning();
        if (d) status.Text = I18n.T("Unsaved changes");
    }

    void Changed() { SetDirty(true); nav.Invalidate(); }
    bool Confirm(string q) => MessageBox.Show(this, q, Text, MessageBoxButtons.YesNo, MessageBoxIcon.Warning) == DialogResult.Yes;
    void Error(string msg) => MessageBox.Show(this, msg, Text, MessageBoxButtons.OK, MessageBoxIcon.Warning);
    void Info(string msg) => MessageBox.Show(this, msg, Text, MessageBoxButtons.OK, MessageBoxIcon.Information);

    // ---------- Building blocks ----------
    // Docks `tops` from the top down, in order, and `fill` into the remaining space.
    static void Stack(Panel host, Control fill, params Control[] tops)
    {
        host.Controls.Add(fill);
        for (int i = tops.Length - 1; i >= 0; i--) host.Controls.Add(tops[i]);
        // Notes wrap at the content width.
        void Wrap() { foreach (var l in tops.OfType<Label>()) l.MaximumSize = new Size(Math.Max(200, host.ClientSize.Width - 8), 0); }
        Wrap();
        host.SizeChanged += (_, _) => Wrap();
    }

    static FlowLayoutPanel Bar(params Control[] items)
    {
        var b = new FlowLayoutPanel { Dock = DockStyle.Top, AutoSize = true, WrapContents = true, Padding = new Padding(0, 0, 0, 12), BackColor = Theme.Bg };
        foreach (var c in items) { c.Margin = new Padding(0, 0, 8, 6); b.Controls.Add(c); }
        return b;
    }

    static Control Note(string text)
    {
        var l = new Label
        {
            Text = text, Dock = DockStyle.Top, AutoSize = true, ForeColor = Theme.Muted,
            Font = Theme.Small, Padding = new Padding(0, 0, 0, 12),
        };
        return l;
    }

    static Label BarLabel(string text, Color? color = null)
    {
        var l = Theme.Label(text, color ?? Theme.Muted, Theme.Small);
        l.Padding = new Padding(0, 7, 0, 0);
        return l;
    }

    static NumericUpDown Num(decimal min, decimal max, decimal value, Action<int> onChange, int width = 110)
    {
        var n = Theme.Number(min, max, value, width);
        n.ValueChanged += (_, _) => onChange((int)n.Value);
        return n;
    }

    record PickItem(string Id, string Label) { public override string ToString() => Label; }

    // A type-to-search dropdown of item IDs, shown by English name.
    static ComboBox Picker(IEnumerable<string> ids)
    {
        var cb = Theme.Combo(editable: true);
        cb.Width = 380;
        cb.AutoCompleteMode = AutoCompleteMode.SuggestAppend;
        cb.AutoCompleteSource = AutoCompleteSource.ListItems;
        cb.Items.AddRange(ids.Select(id => new PickItem(id, $"{GameData.Name(id)}  ({id})"))
            .OrderBy(x => x.Label, StringComparer.OrdinalIgnoreCase).Cast<object>().ToArray());
        return cb;
    }

    static string? Picked(ComboBox cb)
    {
        if (cb.SelectedItem is PickItem p) return p.Id;
        var t = cb.Text.Trim();
        return cb.Items.Cast<PickItem>().FirstOrDefault(x => x.Label.Equals(t, StringComparison.OrdinalIgnoreCase)
            || x.Id.Equals(t, StringComparison.OrdinalIgnoreCase)
            || GameData.Name(x.Id).Equals(t, StringComparison.OrdinalIgnoreCase))?.Id;
    }

    record RowTag(int Slot, string Id);

    static DataGridView Grid()
    {
        var g = new DataGridView
        {
            Dock = DockStyle.Fill, AllowUserToAddRows = false, AllowUserToDeleteRows = false, AllowUserToResizeRows = false,
            RowHeadersVisible = false, SelectionMode = DataGridViewSelectionMode.FullRowSelect, MultiSelect = false,
            AutoSizeColumnsMode = DataGridViewAutoSizeColumnsMode.Fill, EditMode = DataGridViewEditMode.EditOnEnter,
        };
        Theme.Grid(g);
        g.DataError += (_, e) => e.ThrowException = false;
        // Dropdowns apply as soon as a choice is made.
        g.CurrentCellDirtyStateChanged += (_, _) => { if (g.CurrentCell is DataGridViewComboBoxCell) g.CommitEdit(DataGridViewDataErrorContexts.Commit); };
        return g;
    }

    // Grids sit in a bordered card.
    static Card GridCard(DataGridView g)
    {
        var c = new Card { Dock = DockStyle.Fill, Padding = new Padding(1) };
        c.Controls.Add(g);
        return c;
    }

    static DataGridViewTextBoxColumn TextCol(string name, string header, float weight, bool readOnly = true, int minWidth = 40) =>
        new() { Name = name, HeaderText = header, FillWeight = weight, ReadOnly = readOnly, MinimumWidth = minWidth, SortMode = DataGridViewColumnSortMode.NotSortable };

    static DataGridViewComboBoxColumn ComboCol(string name, string header, float weight) => new()
    {
        Name = name, HeaderText = header, FillWeight = weight, DisplayStyle = DataGridViewComboBoxDisplayStyle.Nothing,
        FlatStyle = FlatStyle.Flat, SortMode = DataGridViewColumnSortMode.NotSortable, MaxDropDownItems = 20,
        DefaultCellStyle = { ForeColor = Theme.Accent },
    };

    static void Lock(DataGridViewCell cell, string text = "")
    {
        cell.Value = text;
        cell.ReadOnly = true;
        cell.Style.ForeColor = Theme.Muted;
    }

    // Integer typed into a grid cell, clamped; null if it isn't a number.
    static int? CellInt(DataGridViewCell cell, int min, int max) =>
        int.TryParse(Convert.ToString(cell.Value)?.Replace(",", ""), out var v) ? Math.Clamp(v, min, max) : null;

    static RowTag? Selected(DataGridView g) => g.CurrentRow?.Tag as RowTag;

    // ---------- Player ----------
    void PlayerPage(Panel host)
    {
        var s = save!;
        var card = new Card { Dock = DockStyle.Top, AutoSize = true, AutoSizeMode = AutoSizeMode.GrowAndShrink, Padding = new Padding(22, 16, 22, 16) };
        var t = new TableLayoutPanel { Dock = DockStyle.Top, AutoSize = true, ColumnCount = 3, BackColor = Theme.Panel };
        t.ColumnStyles.Add(new ColumnStyle(SizeType.Absolute, 190));
        t.ColumnStyles.Add(new ColumnStyle(SizeType.Absolute, 150));
        t.ColumnStyles.Add(new ColumnStyle(SizeType.AutoSize));
        void Row(string label, Control input, string hint)
        {
            var l = Theme.Label(label); l.Margin = new Padding(0, 12, 0, 8);
            input.Margin = new Padding(0, 8, 0, 8);
            var h = Theme.Label(hint, Theme.Muted, Theme.Small); h.Margin = new Padding(14, 13, 0, 8);
            t.Controls.Add(l); t.Controls.Add(input); t.Controls.Add(h);
        }
        if (s.Has("PlayerStatus.CurrentRupee"))
            Row(I18n.T("Rupees"), Num(0, 999999, s.GetInt("PlayerStatus.CurrentRupee"), v => { s.SetInt("PlayerStatus.CurrentRupee", v); Changed(); }), I18n.T("Up to 999,999."));
        if (s.Has("PlayerStatus.MaxLife"))
            Row(I18n.T("Heart containers"), Num(1, 40, s.GetInt("PlayerStatus.MaxLife") / 4, v =>
            {
                s.SetInt("PlayerStatus.MaxLife", v * 4);
                if (s.Has("PlayerStatus.Life")) s.SetInt("PlayerStatus.Life", v * 4);
                Changed();
            }), I18n.T("Max 40. Also refills current health."));
        if (s.Has("PlayerStatus.MaxStamina"))
            Row(I18n.T("Max stamina"), Num(0, 3000, (decimal)Math.Round(s.GetFloat("PlayerStatus.MaxStamina")), v => { s.SetFloat("PlayerStatus.MaxStamina", v); Changed(); }),
                I18n.T("1,000 = one wheel. 3,000 is the game's max."));
        if (s.Has("PlayerStatus.MaxEnergy"))
        {
            var e = (decimal)Math.Round(s.GetFloat("PlayerStatus.MaxEnergy"));
            Row(I18n.T("Max Zonai battery"), Num(0, 48000, e, v => { s.SetFloat("PlayerStatus.MaxEnergy", v); Changed(); }),
                I18n.Tf("Raw value. Yours is {0}; raise it in steps the size of the game's upgrades.", e.ToString("N0")));
        }
        card.Controls.Add(t);
        Stack(host, new Panel { Dock = DockStyle.Fill, BackColor = Theme.Bg }, card);
    }

    // ---------- Skyview Towers ----------
    void TowersPage(Panel host)
    {
        var s = save!;
        var list = new ListBox
        {
            Dock = DockStyle.Fill, BorderStyle = BorderStyle.None, DrawMode = DrawMode.OwnerDrawFixed, ItemHeight = 38,
            BackColor = Theme.Panel, ForeColor = Theme.Text, IntegralHeight = false, SelectionMode = SelectionMode.None,
        };
        foreach (var t in Inventory.Towers) list.Items.Add(t);
        list.DrawItem += (_, e) =>
        {
            if (e.Index < 0) return;
            int n = e.Index + 1;
            bool on = Inventory.TowerOn(s, n);
            var r = e.Bounds;
            using (var bg = new SolidBrush(e.Index % 2 == 0 ? Theme.Panel : Color.FromArgb(0x1a, 0x24, 0x2a))) e.Graphics.FillRectangle(bg, r);
            var box = new Rectangle(r.X + 16, r.Y + 10, 18, 18);
            e.Graphics.SmoothingMode = System.Drawing.Drawing2D.SmoothingMode.AntiAlias;
            if (on)
            {
                using var fill = new SolidBrush(Theme.Accent); e.Graphics.FillRectangle(fill, box);
                using var pen = new Pen(Theme.AccentDark, 2.2f);
                e.Graphics.DrawLines(pen, new[] { new Point(box.X + 4, box.Y + 9), new Point(box.X + 8, box.Y + 13), new Point(box.X + 14, box.Y + 5) });
            }
            else { using var pen = new Pen(Theme.Muted, 1.5f); e.Graphics.DrawRectangle(pen, box); }
            TextRenderer.DrawText(e.Graphics, I18n.Tf("{0} Skyview Tower", I18n.T(Inventory.Towers[e.Index])), Theme.Body, new Rectangle(r.X + 48, r.Y, r.Width - 260, r.Height),
                on ? Theme.Text : Theme.Muted, TextFormatFlags.VerticalCenter | TextFormatFlags.Left);
            var state = n == 1 && on ? I18n.T("Activated · story") : on ? I18n.T("Activated") : I18n.T("Not activated");
            TextRenderer.DrawText(e.Graphics, state, Theme.Small, new Rectangle(r.Right - 200, r.Y, 184, r.Height),
                on ? Theme.Accent : Theme.Muted, TextFormatFlags.VerticalCenter | TextFormatFlags.Right);
        };
        list.MouseClick += (_, e) =>
        {
            int i = list.IndexFromPoint(e.Location);
            if (i < 0) return;
            int n = i + 1;
            bool on = Inventory.TowerOn(s, n);
            if (n == 1 && on) { Info(I18n.T("Lookout Landing is part of the story and can't be turned off.")); return; }
            Inventory.SetTower(s, n, !on);
            Changed();
            list.Invalidate(list.GetItemRectangle(i));
        };
        list.Cursor = Cursors.Hand;
        Theme.DarkScroll(list);
        var card = new Card { Dock = DockStyle.Fill, Padding = new Padding(1) };
        card.Controls.Add(list);
        Stack(host, card,
            Bar(Theme.Button(I18n.T("Activate all"), () => { for (int n = 1; n <= 15; n++) Inventory.SetTower(s, n, true); Changed(); Refresh(host); }),
                BarLabel(I18n.T("Click a tower to turn it on or off."))),
            Note(I18n.T("Activating sets a tower as activated, open and discovered: the same three flags the game sets. The tower's own side quest " +
                "(repairs, obstacles, people) isn't marked done, so locals may still talk as if it's broken. Turning a tower off keeps its name discovered.")));
    }

    // ---------- Stackable pouches ----------
    void StackPage(Panel host, string p)
    {
        var s = save!;
        var items = Inventory.Items(s, p)!;
        var countKey = Inventory.CountKey(p);

        var g = Grid();
        g.Columns.AddRange(TextCol("item", I18n.T("ITEM"), 45), TextCol("id", I18n.T("ID"), 40), TextCol("amount", I18n.T("AMOUNT"), 15, readOnly: false));
        g.Columns["amount"]!.DefaultCellStyle.ForeColor = Theme.Accent;
        foreach (var (slotNo, id) in items)
        {
            int amount = s.GetI(countKey, slotNo);
            int r = g.Rows.Add(GameData.Name(id), id, amount);
            g.Rows[r].Tag = new RowTag(slotNo, id);
            g.Rows[r].Cells["id"].Style.ForeColor = Theme.Muted;
            if (amount < 0) Lock(g.Rows[r].Cells["amount"], I18n.T("not stackable"));
        }
        g.CellValueChanged += (_, e) =>
        {
            if (e.RowIndex < 0 || g.Columns[e.ColumnIndex].Name != "amount") return;
            var cell = g.Rows[e.RowIndex].Cells[e.ColumnIndex];
            var tag = (RowTag)g.Rows[e.RowIndex].Tag!;
            var v = CellInt(cell, 0, 999);
            if (v != null) { s.SetI(countKey, tag.Slot, v.Value); Changed(); }
            if (v == null || Convert.ToString(cell.Value) != v.Value.ToString()) Refresh(host);
        };

        var bar = new List<Control>();
        if (GameData.Catalog.TryGetValue(p, out var cat))
        {
            var pick = Picker(cat.Keys);
            var amt = Theme.Number(1, 999, 999, 80);
            bar.AddRange(new Control[] { BarLabel(I18n.T("Add item")), pick, amt, Theme.Button(I18n.T("Add"), () =>
            {
                var id = Picked(pick);
                if (id == null) { Error(I18n.T("Pick an item from the list.")); return; }
                var err = Inventory.AddStack(s, p, id, (int)amt.Value);
                if (err != null) { Error(err); return; }
                Changed(); Refresh(host);
            }, primary: true) });
        }
        if (p == "Material" && items.Count > 0)
            bar.Add(Theme.Button(I18n.T("Set all to 999"), () =>
            {
                foreach (var (slotNo, _) in items) if (s.GetI(countKey, slotNo) >= 0) s.SetI(countKey, slotNo, 999);
                Changed(); Refresh(host);
            }));
        if (p == "KeyItem" && !items.Any(x => x.Id == "Obj_KorokNuts"))
            bar.Add(Theme.Button(I18n.T("Add 100 Korok Seeds"), () =>
            {
                var err = Inventory.AddStack(s, p, "Obj_KorokNuts", 100);
                if (err != null) { Error(err); return; }
                Changed(); Refresh(host);
            }));
        if (items.Any(x => Inventory.CanRemove(p, x.Id)))
            bar.Add(Theme.Button(I18n.T("Remove selected"), () => RemoveSelected(host, g, p)));

        var tops = new List<Control>();
        if (bar.Count > 0) tops.Add(Bar(bar.ToArray()));
        if (p == "KeyItem") tops.Add(Note(I18n.T("Key items are story items, so they can't be removed here. Korok Seeds are the ones you spend at Hestu; adding them doesn't mark Koroks as found.")));
        if (p == "Food") tops.Add(Note(I18n.T("Meals can be restocked here, but new meals can't be added yet.")));
        Stack(host, GridCard(g), tops.ToArray());
    }

    void RemoveSelected(Panel host, DataGridView g, string p)
    {
        var tag = Selected(g);
        if (tag == null) { Error(I18n.T("Select an item first.")); return; }
        if (!Inventory.CanRemove(p, tag.Id)) { Error(I18n.T("This item can't be removed.")); return; }
        if (!Confirm(I18n.Tf("Remove {0}?", GameData.Name(tag.Id)))) return;
        if (p == "Armor")
        {
            var err = Inventory.RemoveArmor(save!, tag.Slot);
            if (err != null) { Error(err); return; }
        }
        else Inventory.RemoveAt(save!, p, tag.Slot);
        Changed(); Refresh(host);
    }

    // ---------- Weapons, bows, shields ----------
    static string[]? fuseLabels;
    static string? fuseLang;
    static Dictionary<string, string>? fuseIdByLabel;
    static string FuseLabel(string id) => $"{(GameData.FuseParts.TryGetValue(id, out var n) ? n : GameData.Name(id))}  ({id})";

    void GearPage(Panel host, string p)
    {
        var s = save!;
        var items = Inventory.Items(s, p)!;
        int cap = Inventory.Capacity(s, p);
        bool fuse = Inventory.CanFuse(p), weapon = p == "Weapon";
        string noFuse = I18n.T("No fuse"), noBonus = I18n.T("No bonus");
        if (fuseLabels == null || fuseLang != I18n.CurrentCode)
        {
            var ids = GameData.FuseParts.Keys.OrderBy(id => GameData.FuseParts[id], StringComparer.OrdinalIgnoreCase).ToList();
            fuseLabels = new[] { noFuse }.Concat(ids.Select(FuseLabel)).ToArray();
            fuseIdByLabel = ids.ToDictionary(FuseLabel, id => id);
            fuseIdByLabel[noFuse] = "";
            fuseLang = I18n.CurrentCode;
        }

        var g = Grid();
        g.Columns.AddRange(TextCol("item", I18n.T("ITEM"), 24, minWidth: 170), TextCol("life", I18n.T("DURABILITY"), 10, readOnly: false, minWidth: 110), TextCol("full", I18n.T("FULL"), 6, minWidth: 60),
            ComboCol("bonus", I18n.T("BONUS"), 20), TextCol("amount", I18n.T("AMOUNT"), 8, readOnly: false, minWidth: 90));
        if (fuse) g.Columns.Add(ComboCol("fuse", I18n.T("FUSE"), 26));
        if (weapon) g.Columns.AddRange(TextCol("fuselife", I18n.T("FUSE DUR."), 9, readOnly: false, minWidth: 100), TextCol("fusecap", I18n.T("MAX"), 5, minWidth: 60));
        g.Columns["life"]!.DefaultCellStyle.ForeColor = Theme.Accent;
        g.Columns["amount"]!.DefaultCellStyle.ForeColor = Theme.Accent;
        g.Columns["full"]!.DefaultCellStyle.ForeColor = Theme.Muted;
        if (weapon) { g.Columns["fuselife"]!.DefaultCellStyle.ForeColor = Theme.Accent; g.Columns["fusecap"]!.DefaultCellStyle.ForeColor = Theme.Muted; }

        var effects = Inventory.Effects[p];
        foreach (var (slotNo, id) in items)
        {
            int r = g.Rows.Add();
            var row = g.Rows[r];
            row.Tag = new RowTag(slotNo, id);
            row.Cells["item"].Value = GameData.Name(id);
            row.Cells["item"].ToolTipText = id;
            row.Cells["life"].Value = s.GetI(Inventory.LifeKey(p), slotNo);
            row.Cells["full"].Value = GameData.Catalog.TryGetValue(p, out var c) && c.TryGetValue(id, out var full) ? full.ToString() : "";
            bool keep = Inventory.Keep.Contains(id);

            var (eff, val) = Inventory.GetEffect(s, p, slotNo);
            if (keep) { row.Cells["bonus"] = new DataGridViewTextBoxCell(); Lock(row.Cells["bonus"], "—"); Lock(row.Cells["amount"]); }
            else
            {
                var cell = (DataGridViewComboBoxCell)row.Cells["bonus"];
                cell.Items.Add(noBonus);
                foreach (var e in effects.Where(e => e.Allowed == null || e.Allowed(id) || e.Name == eff)) cell.Items.Add(I18n.T(e.Label));
                string? rawLabel = eff == "None" ? null : effects.FirstOrDefault(e => e.Name == eff)?.Label;
                string curLabel = eff == "None" ? noBonus : rawLabel != null ? I18n.T(rawLabel) : eff;
                if (!cell.Items.Contains(curLabel)) cell.Items.Add(curLabel);
                cell.Value = curLabel;
                if (eff == "None") { cell.Style.ForeColor = Theme.Muted; Lock(row.Cells["amount"]); }
                else row.Cells["amount"].Value = Math.Max(0, val);
            }

            if (fuse)
            {
                if (keep) { row.Cells["fuse"] = new DataGridViewTextBoxCell(); Lock(row.Cells["fuse"], "—"); }
                else
                {
                    var cell = (DataGridViewComboBoxCell)row.Cells["fuse"];
                    var part = Inventory.GetFuse(s, p, slotNo);
                    cell.Items.AddRange(fuseLabels!);
                    var label = part == "" ? noFuse : FuseLabel(part);
                    if (part != "" && !fuseIdByLabel!.ContainsKey(label)) cell.Items.Add(label);
                    cell.Value = label;
                    if (part == "") cell.Style.ForeColor = Theme.Muted;
                }
            }
            if (weapon)
            {
                int fcap = Inventory.FuseCap(id);
                row.Cells["fusecap"].Value = fcap > 0 ? fcap.ToString() : "";
                if (!keep && Inventory.GetFuse(s, p, slotNo) != "") row.Cells["fuselife"].Value = Math.Max(0, Inventory.GetFuseLife(s, slotNo));
                else Lock(row.Cells["fuselife"]);
            }
        }

        g.CellValueChanged += (_, e) =>
        {
            if (e.RowIndex < 0) return;
            var row = g.Rows[e.RowIndex];
            var tag = (RowTag)row.Tag!;
            var cell = row.Cells[e.ColumnIndex];
            switch (g.Columns[e.ColumnIndex].Name)
            {
                case "life":
                    if (CellInt(cell, 0, 999) is int life) { s.SetI(Inventory.LifeKey(p), tag.Slot, life); Changed(); }
                    break;
                case "bonus":
                    var label = Convert.ToString(cell.Value);
                    var name = label == noBonus ? "None" : effects.FirstOrDefault(x => I18n.T(x.Label) == label)?.Name;
                    if (name != null) { Inventory.SetEffect(s, p, tag.Slot, name); Changed(); }
                    break;
                case "amount":
                    if (CellInt(cell, 0, 120) is int amount) { Inventory.SetEffectValue(s, p, tag.Slot, amount); Changed(); }
                    break;
                case "fuse":
                    var fl = Convert.ToString(cell.Value) ?? "";
                    var partId = fuseIdByLabel!.TryGetValue(fl, out var pid) ? pid : Inventory.GetFuse(s, p, tag.Slot);
                    Inventory.SetFuse(s, p, tag.Slot, partId, tag.Id);
                    Changed();
                    break;
                case "fuselife":
                    if (CellInt(cell, 0, Math.Max(0, Inventory.FuseCap(tag.Id))) is int fl2) { Inventory.SetFuseLife(s, tag.Slot, fl2); Changed(); }
                    break;
                default: return;
            }
            Refresh(host);
        };

        var pick = Picker(GameData.Catalog.TryGetValue(p, out var cat) ? cat.Keys : Enumerable.Empty<string>());
        var bar = Bar(BarLabel(I18n.T("Add item")), pick, Theme.Button(I18n.T("Add"), () =>
        {
            var id = Picked(pick);
            if (id == null) { Error(I18n.T("Pick an item from the list.")); return; }
            var err = Inventory.AddGear(s, p, id);
            if (err != null) { Error(err); return; }
            Changed(); Refresh(host);
        }, primary: true), Theme.Button(I18n.T("Duplicate selected"), () =>
        {
            var tag = Selected(g);
            if (tag == null) { Error(I18n.T("Select an item first.")); return; }
            var err = Inventory.Duplicate(s, p, tag.Slot);
            if (err != null) { Error(err); return; }
            Changed(); Refresh(host);
        }), Theme.Button(I18n.T("Remove selected"), () => RemoveSelected(host, g, p)),
            BarLabel(I18n.Tf("{0} of {1} unlocked slots used", items.Count, cap), items.Count >= cap ? Theme.Warn : Theme.Muted));

        Stack(host, GridCard(g), bar, Note(
            I18n.T("New items come unfused at full durability. Duplicate copies an item with its bonus and fuse. Only your unlocked slots are used.\n" +
            "Bonus: the game rolls +3 to +5 for normal bonuses and +6 to +10 for yellow (+) ones. Bonuses marked * store a guessed value and haven't been tested in-game.") +
            (weapon ? "\n" + I18n.T("Fuse: what's attached. A weapon's fuse also adds extra durability, up to the Max shown; a new fuse gets the full amount.")
                : fuse ? "\n" + I18n.T("Fuse: what's attached. Fusing to a shield adds no durability.") : "")));
    }

    // ---------- Armor ----------
    void ArmorPage(Panel host)
    {
        var s = save!;
        var items = Inventory.Items(s, "Armor")!;
        var g = Grid();
        g.Columns.AddRange(TextCol("item", I18n.T("ITEM"), 55), TextCol("id", I18n.T("ID"), 45));
        foreach (var (slotNo, id) in items)
        {
            int r = g.Rows.Add(GameData.Name(id), id);
            g.Rows[r].Tag = new RowTag(slotNo, id);
            g.Rows[r].Cells["id"].Style.ForeColor = Theme.Muted;
        }
        var pick = Picker(GameData.Catalog["Armor"].Keys);
        Stack(host, GridCard(g), Bar(BarLabel(I18n.T("Add item")), pick, Theme.Button(I18n.T("Add"), () =>
        {
            var id = Picked(pick);
            if (id == null) { Error(I18n.T("Pick an item from the list.")); return; }
            var err = Inventory.AddArmor(s, id);
            if (err != null) { Error(err); return; }
            Changed(); Refresh(host);
        }, primary: true), Theme.Button(I18n.T("Remove selected"), () => RemoveSelected(host, g, "Armor"))),
            Note(I18n.T("Each upgrade level of a piece is its own item, so the list shows every level. Armor you're wearing can't be removed.")));
    }
}
