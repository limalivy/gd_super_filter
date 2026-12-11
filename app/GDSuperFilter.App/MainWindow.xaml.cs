using System;
using System.Collections.Generic;
using System.Collections.ObjectModel;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Text;
using System.Text.Json;
using System.Threading.Tasks;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Media;
using GDSuperFilter.App.Helpers;
using GDSuperFilter.App.Views;
using GDSuperFilter.Core.Compiler;
using GDSuperFilter.Core.Models;
using GDSuperFilter.Core.Services;
using Microsoft.Web.WebView2.Core;

namespace GDSuperFilter.App;

public partial class MainWindow : Window
{
    private readonly ProfileStore _store = new();
    private readonly ObservableCollection<FilterRule> _precisionRules = new();
    private readonly ObservableCollection<FilterRule> _generalRules = new();
    private FilterRule? _selectedRule;
    private FilterProfile _profile = new();
    private ItemCatalog _catalog = new();
    private List<ProviderManifest> _providers = new();
    private bool _suppressUiEvents;
    private bool _blocklyReady;
    private long _ruleSwitchSeq;
    private long _ruleChangedBurstCount;
    private string _selectedRuleLastStatementsJson = "";

    // 模拟器选中的底层路径（界面上只展示友好中文名）
    private string _simBaseRecord = "";
    private string _simPrefixRecord = "";
    private string _simSuffixRecord = "";

    private static readonly JsonSerializerOptions JsonOpts = new()
    {
        PropertyNameCaseInsensitive = true,
        PropertyNamingPolicy = JsonNamingPolicy.CamelCase,
    };

    public MainWindow()
    {
        InitializeComponent();
        DarkTitleBar.Enable(this);
        InitDropdowns();
        PrecisionRuleListBox.ItemsSource = _precisionRules;
        GeneralRuleListBox.ItemsSource = _generalRules;
        Loaded += MainWindow_Loaded;
    }

    private void InitDropdowns()
    {
        FallbackCombo.ItemsSource = StatCatalog.VisibilityOptions;
        FallbackCombo.DisplayMemberPath = nameof(NamedId.LabelZh);

        SimClassCombo.ItemsSource = StatCatalog.ItemClassifications;
        SimClassCombo.DisplayMemberPath = nameof(NamedId.LabelZh);
        int legIdx = -1;
        for (int i = 0; i < StatCatalog.ItemClassifications.Count; i++)
        {
            if (string.Equals(StatCatalog.ItemClassifications[i].Keyword, "legendary", StringComparison.OrdinalIgnoreCase))
            {
                legIdx = i;
                break;
            }
        }
        SimClassCombo.SelectedIndex = legIdx >= 0 ? legIdx : 0;

        string recProxy = InstallerService.GetRecommendedProxyFileName();
        if (InstallProxyBtn != null)
            InstallProxyBtn.Content = $"⚡ 安装代理 (x64/{recProxy} + 运行库)";
    }

    private static void LogApp(string msg)
    {
        try
        {
            string dir = Path.Combine(
                Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                "GDSuperFilter", "logs");
            Directory.CreateDirectory(dir);
            File.AppendAllText(Path.Combine(dir, "app.log"),
                $"[{DateTime.Now:HH:mm:ss.fff}] {msg}\r\n");
        }
        catch { }
    }

    private async void MainWindow_Loaded(object sender, RoutedEventArgs e)
    {
        LogApp("MainWindow_Loaded start");
        RefreshProviders();

        var state = _store.LoadState();
        _suppressUiEvents = true;
        GlobalEnableCheck.IsChecked = state.SuperFilterEnabled;
        AuthorNameBox.Text = state.AuthorName ?? "";
        _suppressUiEvents = false;

        GameDirBox.Text = InstallerService.AutoDetectGameDir() ?? "";
        RefreshDiagnostics();

        // 后台加载或自动重建合并词缀后的双语装备索引缓存，并顺手预热 DLL 词典缓存（不阻塞 UI 线程）
        _catalog = await Task.Run(() =>
        {
            var c = CatalogService.LoadCache();
            if (c != null && c.Entries.Count > 0)
                NativeRuntimeBridge.SyncCatalogToDll(c);
            return c;
        }) ?? new ItemCatalog();
        if (_catalog.Entries.Count == 0 && !string.IsNullOrWhiteSpace(GameDirBox.Text))
        {
            await RebuildCatalogAsync();
        }
        else
        {
            UpdateCatalogStatusText();
        }

        LoadProfilesIntoCombo(state.ActiveProfile);
        await InitBlocklyWebViewAsync();
        LogApp($"MainWindow_Loaded done, catalog entries={_catalog.Entries.Count}");
    }

    private void UpdateCatalogStatusText()
    {
        int bases = _catalog.Entries.Count(e => e.Kind == "base");
        int prefixes = _catalog.Entries.Count(e => e.Kind == "prefix");
        int suffixes = _catalog.Entries.Count(e => e.Kind == "suffix");
        int sets = _catalog.Entries.Count(e => e.Kind == "set");
        int skills = _catalog.Entries.Count(e => e.Kind == "skill");
        int masteries = _catalog.Entries.Count(e => e.Kind == "mastery");
        string rtNote = NativeRuntimeBridge.IsFromLiveDll
            ? $"运行库 v{NativeRuntimeBridge.CurrentSchema.Game.Version}"
            : "⚠ 未检测到 GDSuperFilter.dll（只读快照）";
        StatusBarText.Text = $"{rtNote} · 索引：{bases} 底材 / {prefixes} 前缀 / {suffixes} 后缀 / {sets} 套装 / {masteries} 专精 / {skills} 技能";
    }

    private async Task InitBlocklyWebViewAsync()
    {
        try
        {
            string userData = Path.Combine(_store.RootDir, "webview2_cache");
            var env = await CoreWebView2Environment.CreateAsync(null, userData);
            await BlocklyWebView.EnsureCoreWebView2Async(env);

            string blocklyDir = Path.Combine(AppContext.BaseDirectory, "Assets", "blockly");
            BlocklyWebView.CoreWebView2.SetVirtualHostNameToFolderMapping(
                "gdsf.local", blocklyDir, CoreWebView2HostResourceAccessKind.Allow);
            BlocklyWebView.CoreWebView2.Settings.AreDefaultContextMenusEnabled = true;
            BlocklyWebView.CoreWebView2.WebMessageReceived += BlocklyWebView_WebMessageReceived;
            BlocklyWebView.CoreWebView2.Navigate("https://gdsf.local/editor.html");
        }
        catch (Exception ex)
        {
            WebViewStatusText.Text = $"WebView2 初始化失败: {ex.Message}";
        }
    }

    private void BlocklyWebView_WebMessageReceived(object? sender, CoreWebView2WebMessageReceivedEventArgs e)
    {
        try
        {
            var swMsg = Stopwatch.StartNew();
            string raw = e.TryGetWebMessageAsString();
            using var doc = JsonDocument.Parse(raw);
            string type = doc.RootElement.GetProperty("type").GetString() ?? "";

            if (type == "perf_log")
            {
                string msg = doc.RootElement.TryGetProperty("message", out var mEl) ? (mEl.GetString() ?? "") : "";
                LogApp($"[blockly-perf] {msg}");
                return;
            }
            if (type == "ready")
            {
                _blocklyReady = true;
                WebViewStatusText.Text = NativeRuntimeBridge.IsFromLiveDll
                    ? "Blockly 已就绪（已同步运行库权威 Schema）"
                    : "⚠ 未检测到运行库 DLL（使用内置只读快照）";
                if (!NativeRuntimeBridge.IsFromLiveDll)
                    WebViewStatusText.Foreground = new SolidColorBrush(Color.FromRgb(0xF5, 0x9E, 0x0B));
                LogApp("Blockly WebView2 ready!");
                SendSchemaToBlockly();
                SendProvidersToBlockly();
                if (_selectedRule != null)
                    SendRuleToBlockly(_selectedRule);
            }
            else if (type == "validation_status")
            {
                var errs = new List<string>();
                var warns = new List<string>();
                if (doc.RootElement.TryGetProperty("errors", out var errEl) && errEl.ValueKind == JsonValueKind.Array)
                    foreach (var x in errEl.EnumerateArray()) { var s = x.GetString(); if (!string.IsNullOrEmpty(s)) errs.Add(s); }
                if (doc.RootElement.TryGetProperty("warnings", out var wEl) && wEl.ValueKind == JsonValueKind.Array)
                    foreach (var x in wEl.EnumerateArray()) { var s = x.GetString(); if (!string.IsNullOrEmpty(s)) warns.Add(s); }

                if (errs.Count > 0)
                {
                    WebViewStatusText.Text = $"❌ 规则存在 {errs.Count} 处语法/类型错误";
                    WebViewStatusText.Foreground = new SolidColorBrush(Color.FromRgb(0xF8, 0x71, 0x71));
                    CompileDiagText.Text = "❌ 积木校验失败：" + string.Join(" | ", errs);
                }
                else if (warns.Count > 0)
                {
                    WebViewStatusText.Text = $"⚠ 存在 {warns.Count} 处提示";
                    WebViewStatusText.Foreground = new SolidColorBrush(Color.FromRgb(0xF5, 0x9E, 0x0B));
                    CompileDiagText.Text = "⚠ 积木提示：" + string.Join(" | ", warns);
                }
                else
                {
                    WebViewStatusText.Text = "✅ Blockly 语法与类型校验通过";
                    WebViewStatusText.Foreground = new SolidColorBrush(Color.FromRgb(0x6E, 0xE7, 0xB7));
                }
            }
            else if (type == "rule_changed")
            {
                if (_selectedRule != null && doc.RootElement.TryGetProperty("statements", out var stmtsEl))
                {
                    long burst = ++_ruleChangedBurstCount;
                    double t0 = swMsg.Elapsed.TotalMilliseconds;
                    string stmtsRaw = stmtsEl.GetRawText();
                    bool actuallyChanged = !string.Equals(_selectedRuleLastStatementsJson, stmtsRaw, StringComparison.Ordinal);
                    _selectedRule.Statements = JsonSerializer.Deserialize<List<StmtNode>>(stmtsRaw, JsonOpts) ?? new List<StmtNode>();
                    // 清理旧版字段避免保存混淆
                    _selectedRule.Condition = null;
                    _selectedRule.Action = null;
                    _selectedRuleLastStatementsJson = stmtsRaw;
                    double tDeser = swMsg.Elapsed.TotalMilliseconds;
                    if (actuallyChanged)
                        ApplyCurrentAuthorIfSet(_selectedRule);

                    // 实时执行严格类型检查并反馈到底部诊断栏（纯内存校验，耗时 < 0.5 ms）
                    var typeErrors = new List<string>();
                    GdsfTypeChecker.CheckRule(_selectedRule, _providers.ToDictionary(p => p.ProviderId, StringComparer.OrdinalIgnoreCase), typeErrors.Add);
                    double tCheck = swMsg.Elapsed.TotalMilliseconds;
                    LogApp($"[perf] rule_changed switchSeq={_ruleSwitchSeq} burst#{burst} rule='{_selectedRule.Name}' rawB={raw.Length} deser={tDeser - t0:F2}ms typeCheck={tCheck - tDeser:F2}ms total={tCheck:F2}ms changed={actuallyChanged}");
                    if (typeErrors.Count > 0)
                    {
                        WebViewStatusText.Text = $"❌ 类型错误 ({typeErrors.Count})";
                        WebViewStatusText.Foreground = new SolidColorBrush(Color.FromRgb(0xF8, 0x71, 0x71));
                        CompileDiagText.Text = "❌ 严格类型检查拦截：" + string.Join(" | ", typeErrors);
                    }
                }
            }
            else if (type == "pick_catalog")
            {
                string blockId = doc.RootElement.GetProperty("blockId").GetString() ?? "";
                string kind = doc.RootElement.GetProperty("kind").GetString() ?? "prefix";
                var initial = new List<string>();
                if (doc.RootElement.TryGetProperty("currentRecords", out var curEl) && curEl.ValueKind == JsonValueKind.Array)
                {
                    foreach (var item in curEl.EnumerateArray())
                    {
                        string? s = item.GetString();
                        if (!string.IsNullOrWhiteSpace(s)) initial.Add(s);
                    }
                }

                var dlg = new RecordPickerDialog(_catalog, kind, singleSelect: false, initialRecords: initial) { Owner = this };
                if (dlg.ShowDialog() == true)
                {
                    PostToBlockly(new
                    {
                        type = "catalog_picked",
                        blockId,
                        records = dlg.SelectedRecordPaths,
                        displayLabel = dlg.SelectedDisplayLabel,
                    });
                }
            }
        }
        catch (Exception ex)
        {
            StatusBarText.Text = $"Blockly 消息处理异常: {ex.Message}";
        }
    }

    private void PostToBlockly(object payload)
    {
        if (!_blocklyReady || BlocklyWebView.CoreWebView2 == null) return;
        string json = JsonSerializer.Serialize(payload, JsonOpts);
        BlocklyWebView.CoreWebView2.PostWebMessageAsString(json);
    }

    private void SendSchemaToBlockly()
    {
        if (!_blocklyReady || BlocklyWebView.CoreWebView2 == null) return;
        string raw = NativeRuntimeBridge.CurrentSchemaRawJson;
        string msg = $"{{\"type\":\"set_schema\",\"schema\":{raw}}}";
        BlocklyWebView.CoreWebView2.PostWebMessageAsString(msg);
    }

    private void SendProvidersToBlockly() => PostToBlockly(new { type = "set_providers", providers = _providers });

    private void SendRuleToBlockly(FilterRule rule)
    {
        var sw = Stopwatch.StartNew();
        var stmts = rule.GetEffectiveStatements();
        // 自动将所有嵌套记录节点里的 DBR 路径翻译为人类可读中文名再送入 Blockly
        EnrichDisplayLabels(stmts);
        double tEnrich = sw.Elapsed.TotalMilliseconds;

        string baseName = rule.IsPrecision
            ? (!string.IsNullOrWhiteSpace(rule.TargetBaseRecord)
                ? _catalog.ResolveDisplayName(rule.TargetBaseRecord, includeLevel: true)
                : (rule.TargetBaseName ?? "未指定装备"))
            : "";

        var payload = new
        {
            type = "load_rule",
            switchSeq = _ruleSwitchSeq,
            ruleName = rule.Name,
            category = rule.IsPrecision ? RuleCategories.Precision : RuleCategories.General,
            targetBaseName = baseName,
            statements = stmts,
        };
        if (_blocklyReady && BlocklyWebView.CoreWebView2 != null)
        {
            string json = JsonSerializer.Serialize(payload, JsonOpts);
            double tSer = sw.Elapsed.TotalMilliseconds;
            BlocklyWebView.CoreWebView2.PostWebMessageAsString(json);
            double tPost = sw.Elapsed.TotalMilliseconds;
            LogApp($"[perf] SendRuleToBlockly switchSeq={_ruleSwitchSeq} rule='{rule.Name}' jsonB={json.Length} enrich={tEnrich:F2}ms ser={tSer - tEnrich:F2}ms post={tPost - tSer:F2}ms total={tPost:F2}ms");
        }
    }

    private void EnrichDisplayLabels(List<StmtNode>? stmts)
    {
        if (stmts == null) return;
        foreach (var s in stmts)
        {
            if (s.Kind == "if_chain")
            {
                if (s.Branches != null)
                {
                    foreach (var br in s.Branches)
                    {
                        EnrichExprDisplayLabels(br.Condition);
                        EnrichDisplayLabels(br.Body);
                    }
                }
                EnrichDisplayLabels(s.ElseBody);
            }
        }
    }

    private void EnrichExprDisplayLabels(ExprNode? expr)
    {
        if (expr == null) return;
        if ((expr.Kind == "record_in" || expr.Kind == "skill_augment") && expr.Records != null && expr.Records.Count > 0)
        {
            string resolved = _catalog.ResolveGroupLabel(expr.Records);
            if (!string.IsNullOrEmpty(resolved) && resolved != "未选择")
                expr.DisplayLabel = resolved;
        }
        EnrichExprDisplayLabels(expr.Left);
        EnrichExprDisplayLabels(expr.Right);
        EnrichExprDisplayLabels(expr.Child);
        if (expr.Children != null)
            foreach (var c in expr.Children) EnrichExprDisplayLabels(c);
        if (expr.Args != null)
            foreach (var a in expr.Args) EnrichExprDisplayLabels(a);
    }

    // ---- 方案与两类规则管理 ----
    private void LoadProfilesIntoCombo(string? preferredId)
    {
        var ids = _store.ListProfileIds();
        if (ids.Count == 0)
        {
            var def = CreateDefaultProfile();
            _store.SaveAndCompileProfile(def, _providers, _catalog);
            ids.Add(def.Id);
        }

        _suppressUiEvents = true;
        ProfileCombo.ItemsSource = ids;
        string target = (!string.IsNullOrEmpty(preferredId) && ids.Contains(preferredId)) ? preferredId : ids[0];
        ProfileCombo.SelectedItem = target;
        _suppressUiEvents = false;

        LoadProfile(target);
    }

    private void LoadProfile(string id)
    {
        try
        {
            _profile = _store.LoadProfile(id, _catalog) ?? CreateDefaultProfile();
        }
        catch (Exception ex)
        {
            MessageBox.Show($"加载方案 {id}.gdsf 失败：\n{ex.Message}", "加载错误", MessageBoxButton.OK, MessageBoxImage.Warning);
            _profile = CreateDefaultProfile();
            _profile.Id = id;
        }
        _profile.SortPrecisionRulesCanonical();
        _precisionRules.Clear();
        _generalRules.Clear();

        foreach (var r in _profile.Rules)
        {
            if (r.IsPrecision)
            {
                // 自动将底材 DBR 转化为友好装备名称显示
                if (!string.IsNullOrWhiteSpace(r.TargetBaseRecord))
                {
                    string resolved = _catalog.ResolveDisplayName(r.TargetBaseRecord, includeLevel: true);
                    if (!string.IsNullOrEmpty(resolved))
                    {
                        r.TargetBaseName = resolved;
                        if (string.IsNullOrWhiteSpace(r.Name) || r.Name.Contains(".dbr", StringComparison.OrdinalIgnoreCase))
                            r.Name = resolved;
                    }
                }
                _precisionRules.Add(r);
            }
            else
            {
                _generalRules.Add(r);
            }
        }

        _suppressUiEvents = true;
        FallbackCombo.SelectedIndex = Math.Clamp(_profile.FallbackMode, 0, 2);
        _suppressUiEvents = false;

        if (_precisionRules.Count > 0)
            PrecisionRuleListBox.SelectedIndex = 0;
        else if (_generalRules.Count > 0)
            GeneralRuleListBox.SelectedIndex = 0;
        else
            BindSelectedRule(null);

        StatusBarText.Text = $"已加载方案「{_profile.Name}」（精准规则 {_precisionRules.Count} 条 / 通用规则 {_generalRules.Count} 条）";
    }

    private FilterProfile CreateDefaultProfile() => new()
    {
        SchemaVersion = 2,
        Id = "default",
        Name = "默认终局规则方案",
        FallbackMode = 0,
        Rules = new List<FilterRule>
        {
            new()
            {
                Id = "gen_high_leg",
                Name = "94级传奇全显 + 紫光柱",
                Category = RuleCategories.General,
                Enabled = true,
                Statements = new List<StmtNode>
                {
                    new()
                    {
                        Kind = "if_chain",
                        Branches = new List<IfBranch>
                        {
                            new()
                            {
                                Condition = new ExprNode
                                {
                                    Kind = "and",
                                    Children = new List<ExprNode>
                                    {
                                        new()
                                        {
                                            Kind = "cmp", Op = "eq",
                                            Left = new ExprNode { Kind = "item_class" },
                                            Right = new ExprNode { Kind = "const_int", IntVal = 4 }
                                        },
                                        new()
                                        {
                                            Kind = "cmp", Op = "ge",
                                            Left = new ExprNode { Kind = "item_level" },
                                            Right = new ExprNode { Kind = "const_int", IntVal = 94 }
                                        }
                                    }
                                },
                                Body = new List<StmtNode>
                                {
                                    new()
                                    {
                                        Kind = "result",
                                        StopOnMatch = true,
                                        Action = new RuleAction { Visibility = 1, Beam = 3, Minimap = 3, Sound = 2 }
                                    }
                                }
                            }
                        }
                    }
                }
            },
            new()
            {
                Id = "gen_mi_branch",
                Name = "特绿多分支：双绿强提醒 / 高三抗显示",
                Category = RuleCategories.General,
                Enabled = true,
                Statements = new List<StmtNode>
                {
                    new()
                    {
                        Kind = "if_chain",
                        Branches = new List<IfBranch>
                        {
                            new()
                            {
                                Condition = new ExprNode { Kind = "has_flag", FlagId = 2 },
                                Body = new List<StmtNode>
                                {
                                    new()
                                    {
                                        Kind = "result",
                                        StopOnMatch = true,
                                        Action = new RuleAction { Visibility = 1, Beam = 5, Minimap = 5, Sound = 4 }
                                    }
                                }
                            },
                            new()
                            {
                                Condition = new ExprNode
                                {
                                    Kind = "and",
                                    Children = new List<ExprNode>
                                    {
                                        new() { Kind = "has_flag", FlagId = 0 },
                                        new()
                                        {
                                            Kind = "cmp", Op = "ge",
                                            Left = new ExprNode
                                            {
                                                Kind = "math", Op = "add",
                                                Left = new ExprNode
                                                {
                                                    Kind = "math", Op = "add",
                                                    Left = new ExprNode { Kind = "combat_stat", Domain = 8, CombatType = 6, DmgType = 1 },
                                                    Right = new ExprNode { Kind = "combat_stat", Domain = 8, CombatType = 5, DmgType = 1 }
                                                },
                                                Right = new ExprNode { Kind = "combat_stat", Domain = 8, CombatType = 8, DmgType = 1 }
                                            },
                                            Right = new ExprNode { Kind = "const_float", FloatVal = 90f }
                                        }
                                    }
                                },
                                Body = new List<StmtNode>
                                {
                                    new()
                                    {
                                        Kind = "result",
                                        StopOnMatch = true,
                                        Action = new RuleAction { Visibility = 1, Beam = 4, Minimap = 4, Sound = 3 }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    };

    private List<FilterRule> CollectAllRules() => _precisionRules.Concat(_generalRules).ToList();

    private void ProfileCombo_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_suppressUiEvents || ProfileCombo.SelectedItem is not string id) return;
        LoadProfile(id);
        var st = _store.LoadState();
        st.ActiveProfile = id;
        _store.SaveState(st);
    }

    private void NewProfile_Click(object sender, RoutedEventArgs e)
    {
        string newId = $"profile_{DateTime.Now:yyyyMMdd_HHmmss}";
        var p = CreateDefaultProfile();
        p.Id = newId;
        p.Name = $"自定义方案 {DateTime.Now:MM-dd HH:mm}";
        _store.SaveAndCompileProfile(p, _providers, _catalog);
        LoadProfilesIntoCombo(newId);
    }

    private void SaveAndCompile_Click(object sender, RoutedEventArgs e)
    {
        _profile.SchemaVersion = 2;
        _profile.Rules = CollectAllRules();
        _profile.SortPrecisionRulesCanonical();
        SyncPrecisionListOrder();
        var res = _store.SaveAndCompileProfile(_profile, _providers, _catalog);

        var st = _store.LoadState();
        st.ActiveProfile = _profile.Id;
        st.SuperFilterEnabled = GlobalEnableCheck.IsChecked == true;
        st.AuthorName = AuthorNameBox.Text.Trim();
        _store.SaveState(st);

        if (res.Success)
        {
            string warnStr = res.Warnings.Count > 0
                ? $" | 警告({res.Warnings.Count}): " + string.Join("; ", res.Warnings.Select(w => w.Message))
                : "";
            CompileDiagText.Text = $"✅ 保存并编译成功！{_profile.Id}.gdsf -> {_profile.Id}.sfbin ({res.Bytecode!.Length} B, 精准规则 O(1) {res.PrecisionRuleCount} 条 + 通用规则 {res.GeneralRuleCount} 条, 最大栈深 {res.MaxStackDepth}, 外部导入 {res.ExtImportCount}){warnStr}";
            StatusBarText.Text = $"已保存 .gdsf 并写入热重载字节码: {_store.GetProfileSfbinPath(_profile.Id)}";
        }
        else
        {
            CompileDiagText.Text = "❌ 编译失败：" + string.Join(" | ", res.Errors.Select(err => $"[{err.RuleName}] {err.Message}"));
        }
    }

    private void AuthorNameBox_TextChanged(object sender, TextChangedEventArgs e)
    {
        if (_suppressUiEvents) return;
        var st = _store.LoadState();
        st.AuthorName = AuthorNameBox.Text.Trim();
        _store.SaveState(st);
    }

    private void ApplyCurrentAuthorIfSet(FilterRule rule)
    {
        string author = AuthorNameBox.Text.Trim();
        if (!string.IsNullOrEmpty(author))
        {
            rule.Author = author;
            if (ReferenceEquals(rule, _selectedRule))
                UpdateRuleAuthorDisplay(rule);
        }
    }

    private void UpdateRuleAuthorDisplay(FilterRule? rule)
    {
        if (rule == null)
        {
            RuleAuthorText.Text = "作者：—";
            return;
        }
        RuleAuthorText.Text = string.IsNullOrWhiteSpace(rule.Author)
            ? "作者：未署名"
            : $"作者：{rule.Author}";
    }

    private void InsertPrecisionRuleSorted(FilterRule rule)
    {
        string key = SfbinFormat.NormalizeRecordPath(rule.TargetBaseRecord ?? "");
        int insertAt = 0;
        while (insertAt < _precisionRules.Count)
        {
            string curKey = SfbinFormat.NormalizeRecordPath(_precisionRules[insertAt].TargetBaseRecord ?? "");
            if (string.Compare(key, curKey, StringComparison.Ordinal) < 0)
                break;
            insertAt++;
        }
        _precisionRules.Insert(insertAt, rule);
    }

    private void SyncPrecisionListOrder()
    {
        var sorted = _precisionRules
            .OrderBy(r => SfbinFormat.NormalizeRecordPath(r.TargetBaseRecord ?? ""), StringComparer.Ordinal)
            .ToList();
        var prev = _selectedRule;
        _suppressUiEvents = true;
        _precisionRules.Clear();
        foreach (var r in sorted) _precisionRules.Add(r);
        if (prev != null && prev.IsPrecision)
            PrecisionRuleListBox.SelectedItem = prev;
        _suppressUiEvents = false;
    }

    private void GlobalEnable_Changed(object sender, RoutedEventArgs e)
    {
        if (_suppressUiEvents) return;
        var st = _store.LoadState();
        st.SuperFilterEnabled = GlobalEnableCheck.IsChecked == true;
        st.ActiveProfile = _profile.Id;
        _store.SaveState(st);
        StatusBarText.Text = st.SuperFilterEnabled ? "已启用超级过滤（state.json 已更新）" : "已关闭超级过滤（恢复原版过滤器）";
    }

    private void PrecisionRuleListBox_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_suppressUiEvents) return;
        if (PrecisionRuleListBox.SelectedItem is FilterRule r)
        {
            _suppressUiEvents = true;
            GeneralRuleListBox.SelectedIndex = -1;
            _suppressUiEvents = false;
            BindSelectedRule(r);
        }
    }

    private void GeneralRuleListBox_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_suppressUiEvents) return;
        if (GeneralRuleListBox.SelectedItem is FilterRule r)
        {
            _suppressUiEvents = true;
            PrecisionRuleListBox.SelectedIndex = -1;
            _suppressUiEvents = false;
            BindSelectedRule(r);
        }
    }

    private void BindSelectedRule(FilterRule? rule)
    {
        var sw = Stopwatch.StartNew();
        long seq = ++_ruleSwitchSeq;
        _ruleChangedBurstCount = 0;
        _selectedRule = rule;
        _selectedRuleLastStatementsJson = rule != null
            ? JsonSerializer.Serialize(rule.GetEffectiveStatements(), JsonOpts)
            : "";
        _suppressUiEvents = true;
        if (rule == null)
        {
            RuleNameBox.Text = "";
            RuleCommentBox.Text = "";
            UpdateRuleAuthorDisplay(null);
            RuleTypeBadgeText.Text = "未选中规则";
            RuleTypeBadgeText.Foreground = new SolidColorBrush(Color.FromRgb(0x9A, 0xA4, 0xB4));
        }
        else
        {
            RuleNameBox.Text = rule.Name;
            RuleCommentBox.Text = rule.Comment;
            UpdateRuleAuthorDisplay(rule);
            if (rule.IsPrecision)
            {
                string disp = _catalog.ResolveDisplayName(rule.TargetBaseRecord, includeLevel: true);
                RuleTypeBadgeText.Text = $"🎯 精准过滤器：{disp}";
                RuleTypeBadgeText.Foreground = new SolidColorBrush(Color.FromRgb(0xF3, 0xD6, 0x77));
            }
            else
            {
                RuleTypeBadgeText.Text = "📋 通用过滤器";
                RuleTypeBadgeText.Foreground = new SolidColorBrush(Color.FromRgb(0x7A, 0xB8, 0xFF));
            }
            SendRuleToBlockly(rule);
        }
        _suppressUiEvents = false;
        LogApp($"[perf] BindSelectedRule switchSeq={seq} rule='{rule?.Name ?? "(null)"}' cat={rule?.Category ?? "-"} total={sw.Elapsed.TotalMilliseconds:F2}ms");
    }

    private void RuleMetaChanged(object sender, EventArgs e)
    {
        if (_suppressUiEvents || _selectedRule == null) return;
        bool changed = !string.Equals(_selectedRule.Name, RuleNameBox.Text, StringComparison.Ordinal) ||
                       !string.Equals(_selectedRule.Comment, RuleCommentBox.Text, StringComparison.Ordinal);
        _selectedRule.Name = RuleNameBox.Text;
        _selectedRule.Comment = RuleCommentBox.Text;
        if (changed)
            ApplyCurrentAuthorIfSet(_selectedRule);
        PrecisionRuleListBox.Items.Refresh();
        GeneralRuleListBox.Items.Refresh();
    }

    private void FallbackCombo_SelectionChanged(object sender, SelectionChangedEventArgs e)
    {
        if (_suppressUiEvents || FallbackCombo.SelectedItem is not NamedId fb) return;
        _profile.FallbackMode = fb.Id;
    }

    // ---- 新增精准过滤器（强制先选唯一装备底材；若已存在则自动跳转） ----
    private void AddPrecisionRule_Click(object sender, RoutedEventArgs e)
    {
        if (_catalog.Entries.Count == 0)
        {
            MessageBox.Show("装备数据库尚未加载完成，请稍候或在「扩展提供者与安装诊断」页点击重建索引。", "提示");
            return;
        }

        var dlg = new RecordPickerDialog(_catalog, "base", singleSelect: true) { Owner = this };
        if (dlg.ShowDialog() != true || dlg.SingleSelectedEntry == null)
            return;

        var picked = dlg.SingleSelectedEntry;
        string normPath = SfbinFormat.NormalizeRecordPath(picked.RecordPath);

        // 强约束：每个装备底材只允许建立一条精准过滤器
        var existing = _precisionRules.FirstOrDefault(r =>
            !string.IsNullOrWhiteSpace(r.TargetBaseRecord) &&
            string.Equals(SfbinFormat.NormalizeRecordPath(r.TargetBaseRecord), normPath, StringComparison.Ordinal));
        if (existing != null)
        {
            MessageBox.Show($"装备「{picked.ShortLabel}」已存在精准过滤器，一个装备仅允许建立一条精准过滤器，已自动为您跳转至该规则！",
                "已存在精准过滤器", MessageBoxButton.OK, MessageBoxImage.Information);
            PrecisionRuleListBox.SelectedItem = existing;
            return;
        }

        var r = new FilterRule
        {
            Id = "prec_" + Guid.NewGuid().ToString("N")[..8],
            Name = picked.ShortLabel,
            Category = RuleCategories.Precision,
            TargetBaseRecord = normPath,
            TargetBaseName = picked.ShortLabel,
            Enabled = true,
            Statements = new List<StmtNode>
            {
                new()
                {
                    Kind = "result",
                    StopOnMatch = true,
                    Action = new RuleAction { Visibility = 1, Beam = 3, Minimap = 3 }
                }
            }
        };
        ApplyCurrentAuthorIfSet(r);
        InsertPrecisionRuleSorted(r);
        PrecisionRuleListBox.SelectedItem = r;
    }

    private void AddGeneralRule_Click(object sender, RoutedEventArgs e)
    {
        var r = new FilterRule
        {
            Id = "gen_" + Guid.NewGuid().ToString("N")[..8],
            Name = $"通用规则 {_generalRules.Count + 1}",
            Category = RuleCategories.General,
            Enabled = true,
            Statements = new List<StmtNode>
            {
                new()
                {
                    Kind = "if_chain",
                    Branches = new List<IfBranch>
                    {
                        new()
                        {
                            Condition = new ExprNode
                            {
                                Kind = "cmp", Op = "eq",
                                Left = new ExprNode { Kind = "item_class" },
                                Right = new ExprNode { Kind = "const_int", IntVal = 4 }
                            },
                            Body = new List<StmtNode>
                            {
                                new() { Kind = "result", StopOnMatch = true, Action = new RuleAction { Visibility = 1, Beam = 3 } }
                            }
                        }
                    }
                }
            }
        };
        ApplyCurrentAuthorIfSet(r);
        _generalRules.Add(r);
        GeneralRuleListBox.SelectedItem = r;
    }

    private void DuplicateGeneralRule_Click(object sender, RoutedEventArgs e)
    {
        if (GeneralRuleListBox.SelectedItem is not FilterRule sel) return;
        string json = JsonSerializer.Serialize(sel);
        var copy = JsonSerializer.Deserialize<FilterRule>(json)!;
        copy.Id = "gen_" + Guid.NewGuid().ToString("N")[..8];
        copy.Name += " (副本)";
        ApplyCurrentAuthorIfSet(copy);
        _generalRules.Add(copy);
        GeneralRuleListBox.SelectedItem = copy;
    }

    private void MoveGeneralUp_Click(object sender, RoutedEventArgs e)
    {
        int i = GeneralRuleListBox.SelectedIndex;
        if (i <= 0) return;
        _generalRules.Move(i, i - 1);
        GeneralRuleListBox.SelectedIndex = i - 1;
    }

    private void MoveGeneralDown_Click(object sender, RoutedEventArgs e)
    {
        int i = GeneralRuleListBox.SelectedIndex;
        if (i < 0 || i >= _generalRules.Count - 1) return;
        _generalRules.Move(i, i + 1);
        GeneralRuleListBox.SelectedIndex = i + 1;
    }

    private void DeleteSelectedRule_Click(object sender, RoutedEventArgs e)
    {
        if (_selectedRule == null) return;
        if (_selectedRule.IsPrecision)
        {
            int idx = _precisionRules.IndexOf(_selectedRule);
            if (idx >= 0) _precisionRules.RemoveAt(idx);
            if (_precisionRules.Count > 0) PrecisionRuleListBox.SelectedIndex = Math.Min(idx, _precisionRules.Count - 1);
            else if (_generalRules.Count > 0) GeneralRuleListBox.SelectedIndex = 0;
            else BindSelectedRule(null);
        }
        else
        {
            int idx = _generalRules.IndexOf(_selectedRule);
            if (idx >= 0) _generalRules.RemoveAt(idx);
            if (_generalRules.Count > 0) GeneralRuleListBox.SelectedIndex = Math.Min(idx, _generalRules.Count - 1);
            else if (_precisionRules.Count > 0) PrecisionRuleListBox.SelectedIndex = 0;
            else BindSelectedRule(null);
        }
    }

    private void CopySelectedRuleGdsf_Click(object sender, RoutedEventArgs e)
    {
        if (_selectedRule == null)
        {
            StatusBarText.Text = "请先选择一条规则再复制 .gdsf";
            return;
        }
        var typeErrors = new List<string>();
        GdsfTypeChecker.CheckRule(_selectedRule, _providers.ToDictionary(p => p.ProviderId, StringComparer.OrdinalIgnoreCase), typeErrors.Add);
        if (typeErrors.Count > 0)
        {
            MessageBox.Show("当前规则存在类型错误，请先修正后再复制分享：\n" + string.Join("\n", typeErrors),
                "规则类型错误", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }
        string gdsf = GdsfSyntax.FormatRule(_selectedRule, _catalog);
        Clipboard.SetText(gdsf);
        StatusBarText.Text = $"已复制规则「{_selectedRule.Name}」的 .gdsf 代码（{gdsf.Length} 字符），可直接粘贴至 QQ/微信/Discord";
    }

    private void PasteImportGdsf_Click(object sender, RoutedEventArgs e)
    {
        string clip = Clipboard.ContainsText() ? Clipboard.GetText() : "";
        if (string.IsNullOrWhiteSpace(clip))
        {
            MessageBox.Show("剪贴板为空，请先复制一条或多条 .gdsf 规则文本。", "导入提示", MessageBoxButton.OK, MessageBoxImage.Information);
            return;
        }

        var parsed = GdsfSyntax.ParseRules(clip, _catalog);
        if (!parsed.Success || parsed.Value == null || parsed.Value.Count == 0)
        {
            string msg = parsed.Errors.Count > 0
                ? string.Join("\n", parsed.Errors.Take(10))
                : "未在剪贴板文本中识别到任何 precision 或 rule 声明。";
            MessageBox.Show($"解析 .gdsf 规则失败：\n{msg}", "导入失败", MessageBoxButton.OK, MessageBoxImage.Warning);
            return;
        }

        int added = 0, replaced = 0, skipped = 0;
        FilterRule? firstImported = null;

        foreach (var r in parsed.Value)
        {
            if (r.IsPrecision)
            {
                string normBase = SfbinFormat.NormalizeRecordPath(r.TargetBaseRecord ?? "");
                var existing = _precisionRules.FirstOrDefault(x =>
                    string.Equals(SfbinFormat.NormalizeRecordPath(x.TargetBaseRecord ?? ""), normBase, StringComparison.Ordinal));
                if (existing != null)
                {
                    string disp = _catalog.ResolveDisplayName(normBase, includeLevel: true);
                    var ans = MessageBox.Show(
                        $"装备「{disp}」已存在精准规则「{existing.Name}」，是否用导入的规则「{r.Name}」覆盖？",
                        "精准底材冲突", MessageBoxButton.YesNo, MessageBoxImage.Question);
                    if (ans == MessageBoxResult.Yes)
                    {
                        _precisionRules.Remove(existing);
                        InsertPrecisionRuleSorted(r);
                        firstImported ??= r;
                        replaced++;
                    }
                    else
                    {
                        skipped++;
                    }
                }
                else
                {
                    InsertPrecisionRuleSorted(r);
                    firstImported ??= r;
                    added++;
                }
            }
            else
            {
                _generalRules.Add(r);
                firstImported ??= r;
                added++;
            }
        }

        if (firstImported != null)
        {
            if (firstImported.IsPrecision) PrecisionRuleListBox.SelectedItem = firstImported;
            else GeneralRuleListBox.SelectedItem = firstImported;
        }

        StatusBarText.Text = $"已导入 .gdsf 规则：新增 {added} 条 / 覆盖 {replaced} 条 / 跳过 {skipped} 条（已保留原作者署名）";
    }

    private void TplHighLegendary_Click(object sender, RoutedEventArgs e)
    {
        var def = CreateDefaultProfile();
        var r = def.Rules[0];
        r.Id = "gen_tpl_" + Guid.NewGuid().ToString("N")[..6];
        ApplyCurrentAuthorIfSet(r);
        _generalRules.Add(r);
        GeneralRuleListBox.SelectedItem = r;
    }

    private void TplMiMultiBranch_Click(object sender, RoutedEventArgs e)
    {
        var def = CreateDefaultProfile();
        var r = def.Rules[1];
        r.Id = "gen_tpl_" + Guid.NewGuid().ToString("N")[..6];
        ApplyCurrentAuthorIfSet(r);
        _generalRules.Add(r);
        GeneralRuleListBox.SelectedItem = r;
    }

    // ---- 模拟器 ----
    private void SimPickBase_Click(object sender, RoutedEventArgs e)
    {
        var dlg = new RecordPickerDialog(_catalog, "base", singleSelect: true) { Owner = this };
        if (dlg.ShowDialog() == true && dlg.SingleSelectedEntry != null)
        {
            _simBaseRecord = dlg.SingleSelectedEntry.RecordPath;
            SimBaseDisplayBox.Text = dlg.SingleSelectedEntry.DisplayTitle;
            SimBasePathHint.Text = _simBaseRecord;
        }
    }

    private void SimPickPrefix_Click(object sender, RoutedEventArgs e)
    {
        var dlg = new RecordPickerDialog(_catalog, "prefix", singleSelect: true) { Owner = this };
        if (dlg.ShowDialog() == true && dlg.SingleSelectedEntry != null)
        {
            _simPrefixRecord = dlg.SingleSelectedEntry.RecordPath;
            SimPrefixDisplayBox.Text = dlg.SingleSelectedEntry.PrimaryName;
        }
    }

    private void SimPickSuffix_Click(object sender, RoutedEventArgs e)
    {
        var dlg = new RecordPickerDialog(_catalog, "suffix", singleSelect: true) { Owner = this };
        if (dlg.ShowDialog() == true && dlg.SingleSelectedEntry != null)
        {
            _simSuffixRecord = dlg.SingleSelectedEntry.RecordPath;
            SimSuffixDisplayBox.Text = dlg.SingleSelectedEntry.PrimaryName;
        }
    }

    private void RunSim_Click(object sender, RoutedEventArgs e)
    {
        _profile.Rules = CollectAllRules();
        var comp = new RuleCompiler(_providers, _catalog).Compile(_profile);
        if (!comp.Success || comp.Bytecode == null)
        {
            SimOutputBox.Text = "编译失败：\n" + string.Join("\n", comp.Errors.Select(x => $"[{x.RuleName}] {x.Message}"));
            return;
        }

        var item = new SimulatedItem
        {
            Classification = (SimClassCombo.SelectedItem as NamedId)?.Id ?? 4,
            DropClassification = (SimClassCombo.SelectedItem as NamedId)?.Id ?? 4,
            BaseRecord = _simBaseRecord,
            PrefixRecord = _simPrefixRecord,
            SuffixRecord = _simSuffixRecord,
            ItemLevel = int.TryParse(SimIlvlBox.Text, out int ilvl) ? ilvl : 94,
        };
        item.Flags[0] = SimFlagMi.IsChecked == true;
        item.Flags[1] = SimFlagDr.IsChecked == true;
        item.Flags[2] = item.Flags[0] && item.Flags[1];
        item.Flags[3] = SimFlagSet.IsChecked == true;
        item.Flags[4] = SimFlagAsc.IsChecked == true;
        item.Flags[5] = SimFlagPet.IsChecked == true;

        if (float.TryParse(SimFireModBox.Text, out float fm)) item.PropStats["dmg.fire"] = fm;
        if (float.TryParse(SimFireResBox.Text, out float fr)) item.PropStats["res.fire"] = fr;
        if (float.TryParse(SimColdResBox.Text, out float cr)) item.PropStats["res.cold"] = cr;
        if (float.TryParse(SimLightResBox.Text, out float lr)) item.PropStats["res.lightning"] = lr;
        if (float.TryParse(SimOaBox.Text, out float oa)) item.PropStats["oa"] = oa;
        if (float.TryParse(SimPetDmgBox.Text, out float pd) && pd != 0f)
        {
            item.PropStats["pet.dmg_all"] = pd;
            item.Flags[5] = true; // 有宠物属性时自动标记 HAS_PET_BONUS
        }
        if (float.TryParse(SimCdrBox.Text, out float cdr) && cdr != 0f) item.PropStats["cdr"] = cdr;
        if (int.TryParse(SimAllSkillBox.Text, out int ask) && ask != 0) item.PropStats["skills.all"] = ask;
        if (float.TryParse(SimConvBox.Text, out float cv) && cv != 0f) item.PropStats["conv.phys_fire"] = cv;

        foreach (string line in (SimExtBox.Text ?? "").Split('\n', StringSplitOptions.RemoveEmptyEntries))
        {
            int eq = line.IndexOf('=');
            if (eq <= 0) continue;
            string k = line[..eq].Trim();
            string v = line[(eq + 1)..].Trim();
            int dot = k.IndexOf('.');
            if (dot > 0) item.ReadyProviders.Add(k[..dot]);
            if (int.TryParse(v, out int iv)) item.MockExtValues[k] = iv;
            else if (float.TryParse(v, out float fv)) item.MockExtValues[k] = fv;
            else if (bool.TryParse(v, out bool bv)) item.MockExtValues[k] = bv;
            else item.MockExtValues[k] = v;
        }

        SimulationDecision dec;
        try
        {
            dec = RuleSimulator.Execute(comp.Bytecode, item);
        }
        catch (Exception ex)
        {
            SimOutputBox.Text = $"原生 VM 模拟失败：\n{ex.Message}";
            return;
        }
        var sb = new StringBuilder();
        sb.AppendLine($"字节码尺寸: {comp.Bytecode.Length} bytes | 精准规则: {comp.PrecisionRuleCount} | 通用规则: {comp.GeneralRuleCount} | 最大栈深: {comp.MaxStackDepth}");
        sb.AppendLine($"VM 执行指令数: {dec.InstructionsExecuted} | 实际触发属性读取次数: {dec.StatReads}");
        sb.AppendLine("--------------------------------------------------");
        if (dec.Matched && dec.MatchedRuleIndex >= 0 && dec.MatchedRuleIndex < _profile.Rules.Count)
        {
            var matched = _profile.Rules[dec.MatchedRuleIndex];
            string tag = matched.IsPrecision ? "精准过滤器" : "通用过滤器";
            sb.AppendLine($"命中规则: [{tag}] 「{matched.Name}」");
        }
        else
        {
            sb.AppendLine("命中规则: 无（执行全局兜底策略）");
        }

        sb.AppendLine($"最终显示策略: {StatCatalog.VisibilityOptions.FirstOrDefault(x => x.Id == dec.Visibility)?.LabelZh ?? dec.Visibility.ToString()}");
        sb.AppendLine($"最终光柱效果: {StatCatalog.BeamOptions.FirstOrDefault(x => x.Id == dec.Beam)?.LabelZh ?? dec.Beam.ToString()}");
        sb.AppendLine($"最终小地图图标: {StatCatalog.MinimapOptions.FirstOrDefault(x => x.Id == dec.Minimap)?.LabelZh ?? dec.Minimap.ToString()}");
        sb.AppendLine($"最终掉落音效: {StatCatalog.SoundOptions.FirstOrDefault(x => x.Id == dec.Sound)?.LabelZh ?? dec.Sound.ToString()}");
        SimOutputBox.Text = sb.ToString();
    }

    // ---- 装备数据库缓存重建 ----
    private async void RebuildCatalog_Click(object sender, RoutedEventArgs e) => await RebuildCatalogAsync();

    private async Task RebuildCatalogAsync()
    {
        string dir = GameDirBox.Text.Trim();
        if (string.IsNullOrWhiteSpace(dir))
        {
            MessageBox.Show("请先填写或自动检测 Grim Dawn 安装目录。", "提示");
            return;
        }
        StatusBarText.Text = "正在离线解析 Grim Dawn ARZ/ARC 双语数据库并合并同类词缀...";
        try
        {
            _catalog = await Task.Run(() =>
            {
                var c = CatalogService.BuildFromGameDirectory(dir);
                CatalogService.SaveCache(c);
                NativeRuntimeBridge.SyncCatalogToDll(c);
                return c;
            });
            UpdateCatalogStatusText();
        }
        catch (Exception ex)
        {
            StatusBarText.Text = $"索引重建失败: {ex.Message}";
        }
    }

    // ---- 外部提供者 & 安装诊断 ----
    private void RefreshProviders()
    {
        string snapPath = Path.Combine(_store.RootDir, "providers_snapshot.json");
        _providers = ProviderScanner.ScanDirectory(_store.ProvidersDir, snapPath);
        ProvidersGrid.ItemsSource = _providers;
        SendProvidersToBlockly();
    }

    private void RefreshProviders_Click(object sender, RoutedEventArgs e)
    {
        RefreshProviders();
        StatusBarText.Text = $"已扫描外部扩展提供者：发现 {_providers.Count} 个";
    }

    private void OpenProvidersDir_Click(object sender, RoutedEventArgs e) =>
        Process.Start(new ProcessStartInfo("explorer.exe", _store.ProvidersDir) { UseShellExecute = true });

    private void OpenDataDir_Click(object sender, RoutedEventArgs e) =>
        Process.Start(new ProcessStartInfo("explorer.exe", _store.RootDir) { UseShellExecute = true });

    private void DetectGameDir_Click(object sender, RoutedEventArgs e)
    {
        GameDirBox.Text = InstallerService.AutoDetectGameDir() ?? "";
        RefreshDiagnostics();
    }

    private void RefreshDiagnostics_Click(object sender, RoutedEventArgs e) => RefreshDiagnostics();

    private void RefreshDiagnostics()
    {
        var fp = InstallerService.Inspect(GameDirBox.Text.Trim(), _store.RootDir);
        FingerprintText.Text =
            $"{fp.Summary}\n" +
            $"{NativeRuntimeBridge.LoadStatusMessage}\n" +
            $"代理 DLL (x64/{fp.ProxyFileName}): {(fp.ProxyInstalled ? "已安装" : "未安装")} | " +
            $"运行库 (GDSuperFilter.dll): {(fp.RuntimeDllInstalled ? "已部署" : "未部署")} | " +
            $"GDIB 共存: {(fp.GdibDetected ? "已检测到 GDIB (winmm.dll 正交共存)" : "未检测到")}";

        string logPath = Path.Combine(_store.LogsDir, "runtime.log");
        if (!File.Exists(logPath))
            logPath = Path.Combine(_store.LogsDir, "proxy.log");
        if (File.Exists(logPath))
        {
            var lines = File.ReadLines(logPath).TakeLast(120);
            LogViewerBox.Text = string.Join(Environment.NewLine, lines);
        }
        else
        {
            LogViewerBox.Text = "尚无游戏内运行日志（启动游戏后自动生成至 logs\\runtime.log）。";
        }
    }

    private (string ProxyDll, string RuntimeDll) LocateBuiltNativeDlls()
    {
        string recProxy = InstallerService.GetRecommendedProxyFileName();
        string[] bases =
        {
            Path.Combine(AppContext.BaseDirectory, "native"),
            AppContext.BaseDirectory,
            Path.GetFullPath(Path.Combine(AppContext.BaseDirectory, "..", "..", "..", "..", "..", "build")),
            Path.GetFullPath(Path.Combine(Environment.CurrentDirectory, "build")),
        };
        foreach (string b in bases)
        {
            string p = Path.Combine(b, recProxy);
            string r = Path.Combine(b, "GDSuperFilter.dll");
            if (File.Exists(p) && File.Exists(r)) return (p, r);
        }
        return (Path.Combine(AppContext.BaseDirectory, "native", recProxy),
                Path.Combine(AppContext.BaseDirectory, "native", "GDSuperFilter.dll"));
    }

    private void ImportRuntimeDll_Click(object sender, RoutedEventArgs e)
    {
        var dlg = new Microsoft.Win32.OpenFileDialog
        {
            Title = "选择新版 GDSuperFilter.dll 进行热更新",
            Filter = "GDSF 运行库 (GDSuperFilter.dll)|GDSuperFilter.dll|动态链接库 (*.dll)|*.dll",
            CheckFileExists = true,
        };
        if (dlg.ShowDialog(this) != true) return;

        var (ok, msg) = InstallerService.ImportRuntimeDll(dlg.FileName, _store.RootDir);
        if (ok)
        {
            InitDropdowns();
            SendSchemaToBlockly();
            RefreshProviders();
            UpdateCatalogStatusText();
        }
        MessageBox.Show(msg, ok ? "运行库热更新成功" : "热更新失败", MessageBoxButton.OK, ok ? MessageBoxImage.Information : MessageBoxImage.Warning);
        RefreshDiagnostics();
    }

    private void InstallProxy_Click(object sender, RoutedEventArgs e)
    {
        var (proxy, runtime) = LocateBuiltNativeDlls();
        var (ok, msg) = InstallerService.Install(GameDirBox.Text.Trim(), proxy, runtime, _store.RootDir);
        if (ok)
        {
            InitDropdowns();
            SendSchemaToBlockly();
            RefreshProviders();
            UpdateCatalogStatusText();
        }
        MessageBox.Show(msg, ok ? "安装成功" : "安装中止", MessageBoxButton.OK, ok ? MessageBoxImage.Information : MessageBoxImage.Warning);
        RefreshDiagnostics();
    }

    private void UninstallProxy_Click(object sender, RoutedEventArgs e)
    {
        var (ok, msg) = InstallerService.Uninstall(GameDirBox.Text.Trim(), _store.RootDir);
        MessageBox.Show(msg, ok ? "卸载完成" : "卸载中止", MessageBoxButton.OK, ok ? MessageBoxImage.Information : MessageBoxImage.Warning);
        RefreshDiagnostics();
    }
}
