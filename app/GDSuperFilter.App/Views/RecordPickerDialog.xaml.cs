using System;
using System.Collections.Generic;
using System.Linq;
using System.Windows;
using System.Windows.Controls;
using System.Windows.Data;
using System.Windows.Input;
using GDSuperFilter.App.Helpers;
using GDSuperFilter.Core.Services;

namespace GDSuperFilter.App.Views;

public partial class RecordPickerDialog : Window
{
    private readonly ItemCatalog _catalog;
    private readonly string _kind; // "base" | "prefix" | "suffix" | "set"
    private readonly bool _singleSelect;
    private readonly List<CatalogEntry> _selectedEntries = new();

    public CatalogEntry? SingleSelectedEntry => _selectedEntries.FirstOrDefault();
    public List<string> SelectedRecordPaths { get; private set; } = new();
    public string SelectedDisplayLabel { get; private set; } = "";

    public RecordPickerDialog(
        ItemCatalog catalog,
        string kind,
        bool singleSelect,
        IEnumerable<string>? initialRecords = null)
    {
        InitializeComponent();
        DarkTitleBar.Enable(this);
        _catalog = catalog;
        _kind = kind;
        _singleSelect = singleSelect;

        Title = kind switch
        {
            "base" => "选择装备底材（将锁定为精准过滤器首条件）",
            "prefix" => "选择前缀（已自动合并同类等级/部位变体）",
            "suffix" => "选择后缀（已自动合并同类等级/部位变体）",
            "set" => "选择套装",
            "mastery" => "选择职业专精（支持全部 10 个专精）",
            "skill" => "选择玩家技能（支持按技能名或所属专精搜索，如「士兵 节奏」）",
            _ => "选择条目",
        };
        HintLabel.Text = kind switch
        {
            "base" => "搜索装备：",
            "prefix" => "搜索前缀：",
            "suffix" => "搜索后缀：",
            "set" => "搜索套装：",
            "mastery" => "搜索专精：",
            "skill" => "搜索技能：",
            _ => "搜索：",
        };

        if (kind == "prefix" || kind == "suffix")
        {
            LevelOrVariantCol.Header = "合并变体";
            LevelOrVariantCol.Binding = new Binding(nameof(CatalogEntry.VariantCount));
        }

        if (_singleSelect)
        {
            MultiSelectPanel.Visibility = Visibility.Collapsed;
        }
        else if (initialRecords != null)
        {
            var seen = new HashSet<CatalogEntry>();
            foreach (var p in initialRecords)
            {
                var found = _catalog.FindByRecordPath(p);
                if (found != null && string.Equals(found.Kind, _kind, StringComparison.OrdinalIgnoreCase) && seen.Add(found))
                    _selectedEntries.Add(found);
            }
            UpdateSelectedSummary();
        }

        RefreshList();
        Loaded += (_, _) => SearchBox.Focus();
    }

    private int _totalKindCount = -1;

    private void RefreshList()
    {
        if (ResultGrid == null) return;
        if (_totalKindCount < 0)
        {
            _totalKindCount = _catalog.Search("", _kind, int.MaxValue).Count();
        }
        string query = SearchBox.Text ?? "";
        var rows = _catalog.Search(query, _kind, int.MaxValue).ToList();
        ResultGrid.ItemsSource = rows;
        CountLabel.Text = string.IsNullOrWhiteSpace(query)
            ? $"全部 {rows.Count} 项（已按 DBR 排序）"
            : $"匹配 {rows.Count} / {_totalKindCount} 项";
    }

    private void SearchBox_TextChanged(object sender, TextChangedEventArgs e) => RefreshList();

    private void UpdateSelectedSummary()
    {
        if (_selectedEntries.Count == 0)
        {
            SelectedSummaryText.Text = "尚未选择（双击列表行可直接选定）";
            return;
        }
        int totalPaths = _selectedEntries.Sum(e => e.VariantCount);
        string names = string.Join("、", _selectedEntries.Select(e => e.PrimaryName));
        SelectedSummaryText.Text = $"{names}（共包含 {totalPaths} 条底层变体路径）";
    }

    private void AppendEntry(CatalogEntry entry)
    {
        if (_singleSelect)
        {
            _selectedEntries.Clear();
            _selectedEntries.Add(entry);
            return;
        }
        if (!_selectedEntries.Contains(entry))
            _selectedEntries.Add(entry);
        UpdateSelectedSummary();
    }

    private void AppendSelected_Click(object sender, RoutedEventArgs e)
    {
        if (ResultGrid.SelectedItem is CatalogEntry entry)
            AppendEntry(entry);
    }

    private void ClearSelected_Click(object sender, RoutedEventArgs e)
    {
        _selectedEntries.Clear();
        UpdateSelectedSummary();
    }

    private void FinalizeSelection()
    {
        if (_selectedEntries.Count == 0 && ResultGrid.SelectedItem is CatalogEntry sel)
            _selectedEntries.Add(sel);

        if (_selectedEntries.Count == 0)
        {
            MessageBox.Show("请先选择至少一个条目。", "提示", MessageBoxButton.OK, MessageBoxImage.Information);
            return;
        }

        var paths = new List<string>();
        var seen = new HashSet<string>(StringComparer.OrdinalIgnoreCase);
        foreach (var e in _selectedEntries)
        {
            if (e.RecordPaths.Count > 0)
            {
                foreach (var p in e.RecordPaths)
                    if (seen.Add(p)) paths.Add(p);
            }
            else if (!string.IsNullOrEmpty(e.RecordPath) && seen.Add(e.RecordPath))
            {
                paths.Add(e.RecordPath);
            }
        }

        SelectedRecordPaths = paths;
        SelectedDisplayLabel = _selectedEntries.Count <= 3
            ? string.Join("、", _selectedEntries.Select(e => e.PrimaryName))
            : $"{string.Join("、", _selectedEntries.Take(3).Select(e => e.PrimaryName))} 等{_selectedEntries.Count}项";

        DialogResult = true;
        Close();
    }

    private void ResultGrid_MouseDoubleClick(object sender, MouseButtonEventArgs e)
    {
        if (ResultGrid.SelectedItem is CatalogEntry entry)
        {
            AppendEntry(entry);
            FinalizeSelection();
        }
    }

    private void Ok_Click(object sender, RoutedEventArgs e) => FinalizeSelection();

    private void Cancel_Click(object sender, RoutedEventArgs e)
    {
        DialogResult = false;
        Close();
    }
}
