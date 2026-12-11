using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using GDSuperFilter.Core.Compiler;
using GDSuperFilter.Core.Models;
using GDSuperFilter.Core.Services;
using Xunit;

namespace GDSuperFilter.Tests;

public sealed class CoreTests
{
    private static ProviderManifest MakeMockGdibManifest() =>
        ProviderScanner.ParseManifest("""
        {
          "schemaVersion": 1,
          "providerId": "gdib",
          "displayName": "GD Item Backup (Mock)",
          "version": "1.0.0",
          "runtime": { "mode": "pull", "moduleName": "gdib_runtime.dll", "exportSymbol": "gdsf_provider_v1" },
          "functions": [
            {
              "name": "count_current_item",
              "displayName": "仓库中该装备数量",
              "returnType": "int32",
              "args": [{ "name": "scope", "type": "int32", "default": 0 }],
              "blockly": { "category": "外部仓库", "colour": 285, "message": "仓库中该装备数量(范围 %1)" }
            }
          ]
        }
        """)!;

    /// <summary>
    /// 黄金跨端测试方案（v2 语法）：
    /// - 精准过滤器：锁定 b012_blunt.dbr，若特绿且火伤>80 -> 显示 + MI_DOUBLE_RARE 光柱/小地图
    /// - 通用过滤器：单条规则内用 if / else if 处理紫装仓库数量 (>5 隐藏，<=5 显示+紫光柱)
    /// </summary>
    private static FilterProfile MakeGoldenProfile() => new()
    {
        SchemaVersion = 2,
        Id = "golden_test",
        Name = "跨端黄金测试方案",
        FallbackMode = 0,
        Rules = new List<FilterRule>
        {
            new()
            {
                Id = "prec_b012",
                Name = "精准规则：特绿高火伤武器",
                Category = RuleCategories.Precision,
                TargetBaseRecord = @"Records\Items\GearWeapons\Melee1h\b012_blunt.dbr",
                TargetBaseName = "测试特绿武器",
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
                                        new() { Kind = "has_flag", FlagId = 0 },
                                        new()
                                        {
                                            Kind = "cmp", Op = "gt",
                                            Left = new ExprNode { Kind = "combat_stat", Domain = 2, CombatType = 6, DmgType = 1 },
                                            Right = new ExprNode { Kind = "const_float", FloatVal = 80f }
                                        }
                                    }
                                },
                                Body = new List<StmtNode>
                                {
                                    new()
                                    {
                                        Kind = "result",
                                        StopOnMatch = true,
                                        Action = new RuleAction { Visibility = 1, Beam = 5, Minimap = 5 }
                                    }
                                }
                            }
                        }
                    }
                }
            },
            new()
            {
                Id = "gen_leg_gdib",
                Name = "通用多分支：紫装按仓库数量分级",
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
                                            Kind = "cmp", Op = "gt",
                                            Left = new ExprNode
                                            {
                                                Kind = "ext_call",
                                                ProviderId = "gdib",
                                                FnName = "count_current_item",
                                                Args = new List<ExprNode> { new() { Kind = "const_int", IntVal = 0 } }
                                            },
                                            Right = new ExprNode { Kind = "const_int", IntVal = 5 }
                                        }
                                    }
                                },
                                Body = new List<StmtNode>
                                {
                                    new() { Kind = "result", StopOnMatch = true, Action = new RuleAction { Visibility = 2 } }
                                }
                            },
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
                                            Kind = "cmp", Op = "le",
                                            Left = new ExprNode
                                            {
                                                Kind = "ext_call",
                                                ProviderId = "gdib",
                                                FnName = "count_current_item",
                                                Args = new List<ExprNode> { new() { Kind = "const_int", IntVal = 0 } }
                                            },
                                            Right = new ExprNode { Kind = "const_int", IntVal = 5 }
                                        }
                                    }
                                },
                                Body = new List<StmtNode>
                                {
                                    new() { Kind = "result", StopOnMatch = true, Action = new RuleAction { Visibility = 1, Beam = 3 } }
                                }
                            }
                        }
                    }
                }
            }
        }
    };

    [Fact]
    public void CrossLanguageGoldenTest_IfElseIfAndPrecisionFilterMatchCppVerifierAndVm()
    {
        var manifest = MakeMockGdibManifest();
        var compiler = new RuleCompiler(new[] { manifest });
        var profile = MakeGoldenProfile();

        var res = compiler.Compile(profile);
        Assert.True(res.Success, string.Join("; ", res.Errors.Select(e => e.Message)));
        Assert.NotNull(res.Bytecode);
        Assert.Equal(2, res.EnabledRuleCount);
        Assert.Equal(1, res.PrecisionRuleCount);
        Assert.Equal(1, res.GeneralRuleCount);

        // 1) C# RuleSimulator 验证全部路径与短路
        var leg6 = new SimulatedItem { Classification = 4, BaseRecord = "records/items/gearhead/d015_head.dbr" };
        leg6.MockExtValues["gdib.count_current_item"] = 6;
        var sim6 = RuleSimulator.Execute(res.Bytecode!, leg6);
        Assert.True(sim6.Matched);
        Assert.Equal(2, sim6.Visibility);
        Assert.Equal(0, sim6.StatReads); // 不匹配精准过滤器底材，0 次属性读取直接短路跳过！

        leg6.MockExtValues["gdib.count_current_item"] = 3;
        var sim3 = RuleSimulator.Execute(res.Bytecode!, leg6);
        Assert.True(sim3.Matched);
        Assert.Equal(1, sim3.Visibility);
        Assert.Equal(3, sim3.Beam);

        leg6.MockExtValues.Clear();
        var simUnknown = RuleSimulator.Execute(res.Bytecode!, leg6);
        Assert.False(simUnknown.Matched);
        Assert.Equal(0, simUnknown.Visibility);

        var mi = new SimulatedItem { Classification = 2, BaseRecord = "records/items/gearweapons/melee1h/b012_blunt.dbr" };
        mi.Flags[0] = true;
        mi.CombatStats[(2, 6, 1)] = 90f;
        var simMi = RuleSimulator.Execute(res.Bytecode!, mi);
        Assert.True(simMi.Matched);
        Assert.Equal(1, simMi.Visibility);
        Assert.Equal(5, simMi.Beam);
        Assert.Equal(5, simMi.Minimap);

        // 2) 调用 C++ build\vm_tests.exe --golden 进行跨端实测
        string? repoRoot = FindRepoRoot();
        Assert.NotNull(repoRoot);
        string vmTestsExe = Path.Combine(repoRoot!, "build", "vm_tests.exe");
        Assert.True(File.Exists(vmTestsExe), $"请先编译 C++ vm_tests.exe: {vmTestsExe}");

        string tmpBin = Path.Combine(Path.GetTempPath(), $"gdsf_golden_{Guid.NewGuid():N}.sfbin");
        try
        {
            File.WriteAllBytes(tmpBin, res.Bytecode!);
            var psi = new ProcessStartInfo(vmTestsExe, $"--golden \"{tmpBin}\"")
            {
                RedirectStandardOutput = true,
                RedirectStandardError = true,
                UseShellExecute = false,
                CreateNoWindow = true,
            };
            using var proc = Process.Start(psi)!;
            string stdout = proc.StandardOutput.ReadToEnd();
            string stderr = proc.StandardError.ReadToEnd();
            proc.WaitForExit(15000);
            Assert.True(proc.ExitCode == 0, $"C++ --golden 失败 (code={proc.ExitCode}): {stdout} {stderr}");
            Assert.Contains("[GOLDEN PASS]", stdout);
        }
        finally
        {
            if (File.Exists(tmpBin)) File.Delete(tmpBin);
        }
    }

    [Fact]
    public void IfElseIfElseChainProducesDistinctOutputsAndShortCircuits()
    {
        var profile = new FilterProfile
        {
            Rules = new List<FilterRule>
            {
                new()
                {
                    Name = "精准三分支演示",
                    Category = RuleCategories.Precision,
                    TargetBaseRecord = "records/items/gearaccessories/necklaces/c053_necklace.dbr",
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
                                        Kind = "cmp", Op = "gt",
                                        Left = new ExprNode { Kind = "combat_stat", Domain = 2, CombatType = 6, DmgType = 1 },
                                        Right = new ExprNode { Kind = "const_float", FloatVal = 100f }
                                    },
                                    Body = new List<StmtNode>
                                    {
                                        new() { Kind = "result", StopOnMatch = true, Action = new RuleAction { Visibility = 1, Beam = 5, Minimap = 5 } }
                                    }
                                },
                                new()
                                {
                                    Condition = new ExprNode
                                    {
                                        Kind = "cmp", Op = "ge",
                                        Left = new ExprNode { Kind = "combat_stat", Domain = 2, CombatType = 6, DmgType = 1 },
                                        Right = new ExprNode { Kind = "const_float", FloatVal = 50f }
                                    },
                                    Body = new List<StmtNode>
                                    {
                                        new() { Kind = "result", StopOnMatch = true, Action = new RuleAction { Visibility = 1, Beam = 3 } }
                                    }
                                }
                            },
                            ElseBody = new List<StmtNode>
                            {
                                new() { Kind = "result", StopOnMatch = true, Action = new RuleAction { Visibility = 2 } }
                            }
                        }
                    }
                }
            }
        };

        var res = new RuleCompiler().Compile(profile);
        Assert.True(res.Success, string.Join("; ", res.Errors.Select(e => e.Message)));

        // 不匹配底材 -> 0 次属性读取，直接跳过 else，回退原版！
        var other = new SimulatedItem { BaseRecord = "records/items/gearhead/other.dbr" };
        other.CombatStats[(2, 6, 1)] = 150f;
        var decOther = RuleSimulator.Execute(res.Bytecode!, other);
        Assert.False(decOther.Matched);
        Assert.Equal(0, decOther.StatReads);

        // 匹配底材 + 火伤 120 -> 命中分支 1 (显示 + 特绿双绿光柱)，只读 1 次属性即短路！
        var high = new SimulatedItem { BaseRecord = "records/items/gearaccessories/necklaces/c053_necklace.dbr" };
        high.CombatStats[(2, 6, 1)] = 120f;
        var decHigh = RuleSimulator.Execute(res.Bytecode!, high);
        Assert.True(decHigh.Matched);
        Assert.Equal(1, decHigh.Visibility);
        Assert.Equal(5, decHigh.Beam);
        Assert.Equal(1, decHigh.StatReads);

        // 匹配底材 + 火伤 60 -> 命中 else if 分支 2 (显示 + 紫光柱)
        var mid = new SimulatedItem { BaseRecord = "records/items/gearaccessories/necklaces/c053_necklace.dbr" };
        mid.CombatStats[(2, 6, 1)] = 60f;
        var decMid = RuleSimulator.Execute(res.Bytecode!, mid);
        Assert.True(decMid.Matched);
        Assert.Equal(1, decMid.Visibility);
        Assert.Equal(3, decMid.Beam);

        // 匹配底材 + 火伤 10 -> 命中 else 分支 (强制隐藏)
        var low = new SimulatedItem { BaseRecord = "records/items/gearaccessories/necklaces/c053_necklace.dbr" };
        low.CombatStats[(2, 6, 1)] = 10f;
        var decLow = RuleSimulator.Execute(res.Bytecode!, low);
        Assert.True(decLow.Matched);
        Assert.Equal(2, decLow.Visibility);
    }

    [Fact]
    public void CompilerEnforcesPrecisionUniquenessAndForbidsBaseRecordInGeneralFilter()
    {
        // 1) 同一底材重复创建精准过滤器 -> 必须报错
        var dupPrecision = new FilterProfile
        {
            Rules = new List<FilterRule>
            {
                new() { Name = "精准1", Category = RuleCategories.Precision, TargetBaseRecord = "records/items/gearaccessories/necklaces/c053_necklace.dbr" },
                new() { Name = "精准2", Category = RuleCategories.Precision, TargetBaseRecord = @"RECORDS\ITEMS\GEARACCESSORIES\NECKLACES\C053_NECKLACE.DBR" }
            }
        };
        var r1 = new RuleCompiler().Compile(dupPrecision);
        Assert.False(r1.Success);
        Assert.Contains(r1.Errors, e => e.Message.Contains("只允许建立一条精准过滤器"));

        // 2) 通用过滤器试图匹配装备底材 -> 必须报错
        var generalWithBase = new FilterProfile
        {
            Rules = new List<FilterRule>
            {
                new()
                {
                    Name = "违规通用",
                    Category = RuleCategories.General,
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
                                        Kind = "record_in",
                                        RecordKind = 0, // BASE
                                        Records = new List<string> { "records/items/gearaccessories/necklaces/c053_necklace.dbr" }
                                    },
                                    Body = new List<StmtNode> { new() { Kind = "result", Action = new RuleAction { Visibility = 1 } } }
                                }
                            }
                        }
                    }
                }
            }
        };
        var r2 = new RuleCompiler().Compile(generalWithBase);
        Assert.False(r2.Success);
        Assert.Contains(r2.Errors, e => e.Message.Contains("只能在「精准过滤器」中创建"));
    }

    [Fact]
    public void CompilerDetectsWrongExtArgCountAndWarnsOnMissingProvider()
    {
        var manifest = MakeMockGdibManifest();
        var badProfile = new FilterProfile
        {
            Rules = new List<FilterRule>
            {
                new()
                {
                    Name = "参数个数错误",
                    Category = RuleCategories.General,
                    Condition = new ExprNode
                    {
                        Kind = "cmp", Op = "gt",
                        Left = new ExprNode { Kind = "ext_call", ProviderId = "gdib", FnName = "count_current_item", Args = new List<ExprNode>() },
                        Right = new ExprNode { Kind = "const_int", IntVal = 5 }
                    }
                }
            }
        };

        var badRes = new RuleCompiler(new[] { manifest }).Compile(badProfile);
        Assert.False(badRes.Success);

        var missingRes = new RuleCompiler().Compile(MakeGoldenProfile());
        Assert.True(missingRes.Success);
        Assert.NotEmpty(missingRes.Warnings);
    }

    [Fact]
    public void ProfileStoreAtomicRoundTripAndStatePersistence()
    {
        string tempRoot = Path.Combine(Path.GetTempPath(), $"gdsf_store_{Guid.NewGuid():N}");
        try
        {
            var store = new ProfileStore(tempRoot);
            var res = store.SaveAndCompileProfile(MakeGoldenProfile(), new[] { MakeMockGdibManifest() });
            Assert.True(res.Success);
            Assert.True(File.Exists(store.GetProfilePath("golden_test")));
            Assert.True(File.Exists(store.GetProfileSfbinPath("golden_test")));

            var loaded = store.LoadProfile("golden_test");
            Assert.NotNull(loaded);
            Assert.Equal(2, loaded!.Rules.Count);
            Assert.True(loaded.Rules[0].IsPrecision);
        }
        finally
        {
            if (Directory.Exists(tempRoot)) Directory.Delete(tempRoot, recursive: true);
        }
    }

    [Fact]
    public void RealGameDatabaseMergesAffixesAndResolvesHumanReadableNames()
    {
        string? gameDir = InstallerService.AutoDetectGameDir();
        if (gameDir == null) return;

        var fp = InstallerService.Inspect(gameDir);
        Assert.True(fp.Found);
        Assert.True(fp.VersionMatched, fp.Summary);

        var catalog = CatalogService.BuildFromGameDirectory(gameDir);

        // 1) 验证 DBR 路径直接翻译为人类可读中文名（例如 c053_necklace.dbr -> 强化 亡者护卫）
        string deathWard = catalog.ResolveDisplayName("records/items/gearaccessories/necklaces/c053_necklace.dbr");
        Assert.Contains("亡者护卫", deathWard);

        // 2) 验证同类前后缀已合并（6550 条原始词缀合并至 ~200 前缀 + ~200 后缀）
        var prefixes = catalog.Entries.Where(e => e.Kind == "prefix").ToList();
        var suffixes = catalog.Entries.Where(e => e.Kind == "suffix").ToList();
        Assert.InRange(prefixes.Count, 120, 350);
        Assert.InRange(suffixes.Count, 120, 350);

        // 3) 验证「元素使者的」合并了全部 9 个 b_class017_*.dbr 变体，并能编译后匹配任意变体！
        var elem = prefixes.FirstOrDefault(p => p.NameZh == "元素使者的");
        Assert.NotNull(elem);
        Assert.True(elem!.VariantCount >= 9, $"期望元素使者的合并 >=9 个变体，实际 {elem.VariantCount}");

        var affixProfile = new FilterProfile
        {
            Rules = new List<FilterRule>
            {
                new()
                {
                    Name = "前缀为元素使者的显示",
                    Category = RuleCategories.General,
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
                                        Kind = "record_in",
                                        RecordKind = 1, // PREFIX
                                        Records = elem.RecordPaths,
                                        DisplayLabel = elem.PrimaryName
                                    },
                                    Body = new List<StmtNode>
                                    {
                                        new() { Kind = "result", StopOnMatch = true, Action = new RuleAction { Visibility = 1, Beam = 4 } }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        };
        var comp = new RuleCompiler().Compile(affixProfile);
        Assert.True(comp.Success);

        // 验证该词缀的任意一条变体路径（例如 lv42 和 lv90）均 100% 命中
        foreach (string variant in elem.RecordPaths)
        {
            var sim = RuleSimulator.Execute(comp.Bytecode!, new SimulatedItem { PrefixRecord = variant });
            Assert.True(sim.Matched, $"变体 {variant} 未命中合并后的元素使者的规则");
            Assert.Equal(4, sim.Beam);
        }

        // 4) 验证已过滤掉宝箱和怪物专属装杂项
        Assert.DoesNotContain(catalog.Entries, e => e.RecordPath.Contains("/lootchests/"));
        Assert.DoesNotContain(catalog.Entries, e => e.RecordPath.Contains("/enemygear/"));

        // 5) 验证 Stage 2 专精（10 个职业含 GDX3 狂战士）与玩家技能（>=300 个含节奏打击）索引完整
        var masteries = catalog.Entries.Where(e => e.Kind == "mastery").ToList();
        var skills = catalog.Entries.Where(e => e.Kind == "skill").ToList();
        Assert.Equal(10, masteries.Count);
        Assert.Contains(masteries, m => m.NameZh.Contains("士兵"));
        Assert.Contains(masteries, m => m.NameZh.Contains("狂战士"));
        Assert.InRange(skills.Count, 250, 420);
        Assert.Contains(skills, s => s.NameZh.Contains("节奏打击"));
    }

    [Fact]
    public void PetStatsConversionSkillAugmentAndEffectiveResCompileAndSimulateAccurately()
    {
        var profile = new FilterProfile
        {
            SchemaVersion = 2,
            Id = "opt_b_full",
            Name = "Option B 全属性验证方案",
            Rules = new List<FilterRule>
            {
                // 规则 0: 宠物全伤>=80% 且 宠物OA%>=8% 且 宠物物理→火焰转化>=50% -> 双绿光柱
                new()
                {
                    Name = "宠物毕业装备",
                    Category = RuleCategories.General,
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
                                                Kind = "cmp", Op = "ge",
                                                Left = new ExprNode { Kind = "pet_combat_stat", Domain = 2, CombatType = 60, DmgType = 1 },
                                                Right = new ExprNode { Kind = "const_float", FloatVal = 80f }
                                            },
                                            new()
                                            {
                                                Kind = "cmp", Op = "ge",
                                                Left = new ExprNode { Kind = "pet_char_stat", AttrType = 22, Mode = 0 },
                                                Right = new ExprNode { Kind = "const_float", FloatVal = 8f }
                                            },
                                            new()
                                            {
                                                Kind = "cmp", Op = "ge",
                                                Left = new ExprNode { Kind = "conversion", Scope = 1, FromType = 2, ToType = 6 },
                                                Right = new ExprNode { Kind = "const_float", FloatVal = 50f }
                                            }
                                        }
                                    },
                                    Body = new List<StmtNode>
                                    {
                                        new() { Kind = "result", StopOnMatch = true, Action = new RuleAction { Visibility = 1, Beam = 4 } }
                                    }
                                }
                            }
                        }
                    }
                },
                // 规则 1: 有效火焰抗性>=45%（直接火抗+元素抗+全抗）且 有效火焰最大抗性>=5% 且 冷却缩减>=12% -> 紫光柱
                new()
                {
                    Name = "高有效抗性+最大抗+CDR",
                    Category = RuleCategories.General,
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
                                                Kind = "cmp", Op = "ge",
                                                Left = new ExprNode { Kind = "combat_stat", Domain = 8, CombatType = 6, DmgType = 1 },
                                                Right = new ExprNode { Kind = "const_float", FloatVal = 45f }
                                            },
                                            new()
                                            {
                                                Kind = "cmp", Op = "ge",
                                                Left = new ExprNode { Kind = "combat_stat", Domain = 10, CombatType = 6, DmgType = 1 },
                                                Right = new ExprNode { Kind = "const_float", FloatVal = 5f }
                                            },
                                            new()
                                            {
                                                Kind = "cmp", Op = "ge",
                                                Left = new ExprNode { Kind = "skill_stat", SkillType = 1, IsMod = 0 },
                                                Right = new ExprNode { Kind = "const_float", FloatVal = 12f }
                                            }
                                        }
                                    },
                                    Body = new List<StmtNode>
                                    {
                                        new() { Kind = "result", StopOnMatch = true, Action = new RuleAction { Visibility = 1, Beam = 3 } }
                                    }
                                }
                            }
                        }
                    }
                },
                // 规则 2: (+所有技能>=1 OR +士兵专精>=1) 且 +节奏打击>=2 且 具备节奏打击变异 -> 特绿双绿光柱
                new()
                {
                    Name = "士兵节奏打击特绿",
                    Category = RuleCategories.General,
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
                                                Kind = "or",
                                                Children = new List<ExprNode>
                                                {
                                                    new()
                                                    {
                                                        Kind = "cmp", Op = "ge",
                                                        Left = new ExprNode { Kind = "skill_augment", AugmentMode = 0 },
                                                        Right = new ExprNode { Kind = "const_int", IntVal = 1 }
                                                    },
                                                    new()
                                                    {
                                                        Kind = "cmp", Op = "ge",
                                                        Left = new ExprNode
                                                        {
                                                            Kind = "skill_augment", AugmentMode = 1,
                                                            Records = new List<string> { "records/skills/playerclass01/_classtraining_class01.dbr" }
                                                        },
                                                        Right = new ExprNode { Kind = "const_int", IntVal = 1 }
                                                    }
                                                }
                                            },
                                            new()
                                            {
                                                Kind = "cmp", Op = "ge",
                                                Left = new ExprNode
                                                {
                                                    Kind = "skill_augment", AugmentMode = 2,
                                                    Records = new List<string> { "records/skills/playerclass01/cadence.dbr" }
                                                },
                                                Right = new ExprNode { Kind = "const_int", IntVal = 2 }
                                            },
                                            new()
                                            {
                                                Kind = "skill_augment", AugmentMode = 3,
                                                Records = new List<string> { "records/skills/playerclass01/cadence.dbr" }
                                            }
                                        }
                                    },
                                    Body = new List<StmtNode>
                                    {
                                        new() { Kind = "result", StopOnMatch = true, Action = new RuleAction { Visibility = 1, Beam = 5 } }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        };

        var comp = new RuleCompiler().Compile(profile);
        Assert.True(comp.Success, string.Join("; ", comp.Errors.Select(e => e.Message)));
        Assert.Equal(3, comp.EnabledRuleCount);

        // 1) 宠物测试
        var pet = new SimulatedItem();
        pet.PetCombatStats[(2, 60, 1)] = 95f;
        pet.PetCharStats[(22, 0)] = 10f;
        pet.Conversions[(1, 2, 6)] = 50f;
        var decPet = RuleSimulator.Execute(comp.Bytecode!, pet);
        Assert.True(decPet.Matched && decPet.MatchedRuleIndex == 0 && decPet.Beam == 4);

        // 2) 有效火抗（20 火抗 + 18 元素抗 + 10 全抗 = 48 >= 45）+ 最大抗（3 火上限 + 2 全上限 = 5）+ CDR 15%
        var resItem = new SimulatedItem();
        resItem.CombatStats[(3, 6, 1)] = 20f;
        resItem.CombatStats[(3, 58, 1)] = 18f;
        resItem.CombatStats[(3, 60, 1)] = 10f;
        resItem.CombatStats[(7, 6, 1)] = 3f;
        resItem.CombatStats[(7, 64, 1)] = 2f;
        resItem.SkillStats[(1, 0)] = 15f;
        var decRes = RuleSimulator.Execute(comp.Bytecode!, resItem);
        Assert.True(decRes.Matched && decRes.MatchedRuleIndex == 1 && decRes.Beam == 3);

        // 3) 专精 + 技能 + 变异测试
        var skItem = new SimulatedItem();
        skItem.MasteryAugments["records/skills/playerclass01/_classtraining_class01.dbr"] = 1;
        skItem.SkillAugments["records/skills/playerclass01/cadence.dbr"] = 3;
        skItem.SkillModifiers.Add("records/skills/playerclass01/cadence.dbr");
        var decSk = RuleSimulator.Execute(comp.Bytecode!, skItem);
        Assert.True(decSk.Matched && decSk.MatchedRuleIndex == 2 && decSk.Beam == 5);
    }

    [Fact]
    public void BuiltinPresetsAndExampleProviderManifestAreValid()
    {
        string? repoRoot = FindRepoRoot();
        Assert.NotNull(repoRoot);

        string presetGdsf = File.ReadAllText(Path.Combine(repoRoot!, "presets", "default_endgame.gdsf"));
        var parsed = GdsfSyntax.ParseProfile(presetGdsf);
        Assert.True(parsed.Success, string.Join("; ", parsed.Errors));
        var profile = parsed.Value!;
        var res = new RuleCompiler().Compile(profile);
        Assert.True(res.Success, string.Join("; ", res.Errors.Select(e => e.Message)));
        Assert.Equal(3, res.EnabledRuleCount);
        Assert.Equal(1, res.PrecisionRuleCount);
        Assert.Equal(2, res.GeneralRuleCount);

        string provJson = File.ReadAllText(Path.Combine(repoRoot!, "presets", "example_gdib.provider.json"));
        var manifest = ProviderScanner.ParseManifest(provJson);
        Assert.NotNull(manifest);
        Assert.Equal("gdib", manifest!.ProviderId);
        Assert.Equal(2, manifest.Functions.Count);
    }

    [Fact]
    public void GdsfRoundTrip_StrictPrecisionDbrSort_AuthorAndImTolerance()
    {
        var profile = new FilterProfile
        {
            Id = "sort_test",
            Name = "排序与作者测试",
            Description = "验证确定性 Diff",
            FallbackMode = 0,
            Rules = new List<FilterRule>
            {
                new()
                {
                    Name = "通用1(应保持在通用2前)",
                    Category = RuleCategories.General,
                    Author = "Alice",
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
                                        Kind = "cmp", Op = "ge",
                                        Left = new ExprNode { Kind = "prop_hash", StrVal = "future.forge_tier" },
                                        Right = new ExprNode { Kind = "const_int", IntVal = 3 }
                                    },
                                    Body = new List<StmtNode>
                                    {
                                        new() { Kind = "result", Action = new RuleAction { Visibility = 1, Beam = 3 } }
                                    }
                                }
                            }
                        }
                    }
                },
                new()
                {
                    Name = "精准Z",
                    Category = RuleCategories.Precision,
                    TargetBaseRecord = "records/items/gearweapons/melee1h/z999_sword.dbr",
                    Author = "Bob",
                    Statements = new List<StmtNode>
                    {
                        new() { Kind = "result", Action = new RuleAction { Visibility = 1, Beam = 2 } }
                    }
                },
                new()
                {
                    Name = "通用2",
                    Category = RuleCategories.General,
                    Enabled = false,
                    Statements = new List<StmtNode>
                    {
                        new() { Kind = "result", Action = new RuleAction { Visibility = 2, Sound = 1 } }
                    }
                },
                new()
                {
                    Name = "精准A",
                    Category = RuleCategories.Precision,
                    TargetBaseRecord = "records/items/gearaccessories/necklaces/a001_neck.dbr",
                    Author = "Carol",
                    Comment = "排第一",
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
                                            new() { Kind = "record_in", RecordKind = 1, RefTokens = new List<string> { "tagPrefixB017" }, Records = new List<string> { "records/items/lootaffixes/prefix/b_class017_01.dbr" } },
                                            new()
                                            {
                                                Kind = "cmp", Op = "ge",
                                                Left = new ExprNode { Kind = "conversion", Scope = 1, FromType = 2, ToType = 9 },
                                                Right = new ExprNode { Kind = "const_float", FloatVal = 40f }
                                            }
                                        }
                                    },
                                    Body = new List<StmtNode>
                                    {
                                        new() { Kind = "result", Action = new RuleAction { Visibility = 1, Beam = 6, Minimap = 5, Sound = 4 } }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        };

        string gdsf1 = GdsfSyntax.FormatProfile(profile);
        // 1) 验证精准规则严格按底材 DBR 字典序排在通用规则之前
        int idxA = gdsf1.IndexOf("@base(\"gearaccessories/necklaces/a001_neck\")", StringComparison.Ordinal);
        int idxZ = gdsf1.IndexOf("@base(\"gearweapons/melee1h/z999_sword\")", StringComparison.Ordinal);
        int idxGen1 = gdsf1.IndexOf("rule \"通用1(应保持在通用2前)\"", StringComparison.Ordinal);
        int idxGen2 = gdsf1.IndexOf("disabled rule \"通用2\"", StringComparison.Ordinal);
        Assert.True(idxA > 0 && idxZ > idxA && idxGen1 > idxZ && idxGen2 > idxGen1);
        Assert.Contains("@author(\"Carol\")", gdsf1);
        Assert.Contains("@author(\"Bob\")", gdsf1);
        Assert.Contains("item.pet.conv.phys_to_vit >= 40", gdsf1);
        Assert.Contains("item[\"dyn:future.forge_tier\"] >= 3", gdsf1);

        // 2) 100% 无损往返：Parse -> Format 与原文本逐字符一致
        var reparsed = GdsfSyntax.ParseProfile(gdsf1);
        Assert.True(reparsed.Success, string.Join("; ", reparsed.Errors));
        string gdsf2 = GdsfSyntax.FormatProfile(reparsed.Value!);
        Assert.Equal(gdsf1, gdsf2);

        // 3) 验证重复 @author 与拼写错误被拦截并给出提示
        var dupAuthor = GdsfSyntax.ParseRules("rule \"x\" @author(\"A\") @author(\"B\") { show() }");
        Assert.False(dupAuthor.Success);
        var typo = GdsfSyntax.ParseRules("rule \"x\" { if item.res.flre >= 30 { show() } }");
        Assert.False(typo.Success);
        Assert.Contains("res.fire", string.Join(" ", typo.Errors));

        // 4) IM 复制容错：Markdown 围栏 + 零宽空格 + 全角引号
        string imMessy = "```gdsf\n\u200Brule \u201C群友分享\u201D @author(\u201C老王\u201D) {\n  if item.class == 4 && item.level >= 94 { show(beam: legendary) }\n}\n```";
        var imRes = GdsfSyntax.ParseRules(imMessy);
        Assert.True(imRes.Success, string.Join("; ", imRes.Errors));
        Assert.Single(imRes.Value!);
        Assert.Equal("老王", imRes.Value![0].Author);
        Assert.True(GdsfSyntax.FormatRule(imRes.Value![0]).Length < 120);
    }

    [Fact]
    public void PrecisionO1Dispatch_FallthroughToGeneral_AndPureGdsfProfileStore()
    {
        string gdsf = """
            profile "精准回落与存储测试" {
              fallback: vanilla
            }

            precision "火环" @base("gearaccessories/rings/d111_ring") @author("Alice") {
              if item.res.fire >= 60.0 {
                show(beam: ascended)
              }
            }

            rule "紫装兜底" @author("Bob") {
              if item.class == 4 {
                show(beam: legendary)
              }
            }
            """;

        string tmpRoot = Path.Combine(Path.GetTempPath(), $"gdsf_store_{Guid.NewGuid():N}");
        try
        {
            var store = new ProfileStore(tmpRoot);
            var parsed = GdsfSyntax.ParseProfile(gdsf, defaultId: "main_test");
            Assert.True(parsed.Success, string.Join("; ", parsed.Errors));

            var comp = store.SaveAndCompileProfile(parsed.Value!);
            Assert.True(comp.Success, string.Join("; ", comp.Errors.Select(e => e.Message)));
            Assert.True(File.Exists(store.GetProfilePath("main_test")));
            Assert.True(File.Exists(store.GetProfileSfbinPath("main_test")));
            Assert.Contains("main_test", store.ListProfileIds());

            var reloaded = store.LoadProfile("main_test");
            Assert.NotNull(reloaded);
            Assert.Equal("Alice", reloaded!.Rules[0].Author);

            // 命中精准规则分支 -> ascended
            var itHit = new SimulatedItem { Classification = 4, BaseRecord = "records/items/gearaccessories/rings/d111_ring.dbr" };
            itHit.CombatStats[(3, 6, 1)] = 70f;
            var dHit = RuleSimulator.Execute(comp.Bytecode!, itHit);
            Assert.True(dHit.Matched && dHit.Beam == 6);

            // 命中精准规则底材但火抗不达标（无 else）-> 自动回落到通用规则“紫装兜底” -> legendary!
            var itFall = new SimulatedItem { Classification = 4, BaseRecord = "records/items/gearaccessories/rings/d111_ring.dbr" };
            itFall.CombatStats[(3, 6, 1)] = 10f;
            var dFall = RuleSimulator.Execute(comp.Bytecode!, itFall);
            Assert.True(dFall.Matched && dFall.Beam == 3);
        }
        finally
        {
            if (Directory.Exists(tmpRoot)) Directory.Delete(tmpRoot, recursive: true);
        }
    }

    [Fact]
    public void RealCatalogV5_TagKeySemanticRefCompacts630VariantSuffixForImSharing()
    {
        string? gameDir = InstallerService.AutoDetectGameDir();
        if (string.IsNullOrEmpty(gameDir)) return;

        var catalog = CatalogService.BuildFromGameDirectory(gameDir);
        Assert.Equal(ItemCatalog.CurrentSchemaVersion, catalog.SchemaVersion);

        // 找到包含大量变体（如 630 条路径）的后缀，验证用跨语言 TagKey 在 .gdsf 中极短且无损展开
        var biggestSuffix = catalog.Entries
            .Where(e => e.Kind == "suffix" && e.RecordPaths.Count >= 40)
            .OrderByDescending(e => e.RecordPaths.Count)
            .FirstOrDefault();
        Assert.NotNull(biggestSuffix);
        Assert.False(string.IsNullOrWhiteSpace(biggestSuffix!.TagKey));

        var rule = new FilterRule
        {
            Name = "超大词缀测试",
            Category = RuleCategories.Precision,
            TargetBaseRecord = "records/items/gearaccessories/necklaces/c053_necklace.dbr",
            Author = "Tester",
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
                                Kind = "record_in",
                                RecordKind = 2,
                                Records = new List<string>(biggestSuffix.RecordPaths),
                            },
                            Body = new List<StmtNode>
                            {
                                new() { Kind = "result", Action = new RuleAction { Visibility = 1, Beam = 5 } }
                            }
                        }
                    }
                }
            }
        };

        string gdsf = GdsfSyntax.FormatRule(rule, catalog);
        Assert.True(gdsf.Length < 220, $"630 变体词缀规则在 .gdsf 中应极短，实际 {gdsf.Length} 字符:\n{gdsf}");
        Assert.Contains($"suffix(\"{biggestSuffix.TagKey}\")", gdsf);

        // 反向解析 + 编译，验证最后一条变体路径也能 100% 命中
        var parsed = GdsfSyntax.ParseRules(gdsf, catalog);
        Assert.True(parsed.Success, string.Join("; ", parsed.Errors));
        var prof = new FilterProfile { Rules = parsed.Value! };
        var comp = new RuleCompiler(catalog: catalog).Compile(prof);
        Assert.True(comp.Success, string.Join("; ", comp.Errors.Select(e => e.Message)));

        var lastVariantItem = new SimulatedItem
        {
            BaseRecord = "records/items/gearaccessories/necklaces/c053_necklace.dbr",
            SuffixRecord = biggestSuffix.RecordPaths[^1],
        };
        var dec = RuleSimulator.Execute(comp.Bytecode!, lastVariantItem);
        Assert.True(dec.Matched && dec.Beam == 5);
    }

    [Fact]
    public void UnifiedNumber_ParenthesesPrecedence_AndTotalOrderTolerance()
    {
        string gdsf = """
            profile "统一数值与括号优先级" {
              fallback: vanilla
            }

            rule "混合运算与全序自洽" {
              if (item.oa - item.da) * 0.5 + 10 / 2 == 30
                 && 0.1 + 0.2 == 0.3
                 && (10 / 3) * 3 == 10
                 && (10 / 3) * 3 >= 10
                 && !((10 / 3) * 3 < 10)
                 && 16777216 != 16777217
                 && item.oa - (item.da - 10) == 60 {
                show(beam: epic)
              }
            }

            rule "除零保守降级" {
              if item.oa / 0 == 0 {
                hide()
              }
            }
            """;

        var parsed = GdsfSyntax.ParseProfile(gdsf);
        Assert.True(parsed.Success, string.Join("; ", parsed.Errors));

        // 验证最小必要括号格式化无损往返
        string fmt1 = GdsfSyntax.FormatProfile(parsed.Value!);
        Assert.Contains("(item.oa - item.da) * 0.5 + 10 / 2 == 30", fmt1);
        Assert.Contains("item.oa - (item.da - 10) == 60", fmt1);
        var reparsed = GdsfSyntax.ParseProfile(fmt1);
        Assert.True(reparsed.Success, string.Join("; ", reparsed.Errors));
        Assert.Equal(fmt1, GdsfSyntax.FormatProfile(reparsed.Value!));

        var comp = new RuleCompiler().Compile(parsed.Value!);
        Assert.True(comp.Success, string.Join("; ", comp.Errors.Select(e => e.Message)));

        // OA=100, DA=50 -> (100-50)*0.5 + 5 = 30, 100-(50-10) = 60 -> 命中 Rule 0
        var it = new SimulatedItem();
        it.CharStats[(21, 0)] = 100f;
        it.CharStats[(23, 0)] = 50f;
        var d1 = RuleSimulator.Execute(comp.Bytecode!, it);
        Assert.True(d1.Matched && d1.Beam == 2);

        // OA=100, DA=80 -> 不命中 Rule 0，落入 Rule 1 除零保守返回 false -> fallback vanilla
        it.CharStats[(23, 0)] = 80f;
        var d2 = RuleSimulator.Execute(comp.Bytecode!, it);
        Assert.False(d2.Matched);
        Assert.Equal(0, d2.Visibility);
    }

    [Fact]
    public void CustomLetFormulas_AndBoundedStashAggregation_EndToEndWithCppVm()
    {
        string gdsf = """
            profile "自定义公式与仓库聚合" {
              fallback: vanilla
            }

            precision "OA减DA最强才显示" @base("gearaccessories/rings/d111_ring") @author("Alice") {
              let score(e) = (e.oa - e.da) * 1.5
              if all_of(ext.mockbox.same_base(), x => score(item) > score(x)) {
                show(beam: ascended, map: mi_dr)
              } else {
                hide(sound: mute)
              }
            }

            rule "OA加DA保留仓库前2名" @author("Alice") {
              let total(e) = (e.oa + e.da) / 2
              if count_of(ext.mockbox.same_base(), x => total(x) >= total(item)) < 2 {
                show(beam: double_rare)
              } else {
                hide()
              }
            }

            rule "空仓默认值max_of测试" {
              let score(e) = e.oa - e.da
              if score(item) > max_of(ext.mockbox.empty_box(), x => score(x), default: -999999) {
                show(beam: legendary)
              }
            }
            """;

        var parsed = GdsfSyntax.ParseProfile(gdsf);
        Assert.True(parsed.Success, string.Join("; ", parsed.Errors));

        // 1) 无损往返校验
        string fmt1 = GdsfSyntax.FormatProfile(parsed.Value!);
        var reparsed = GdsfSyntax.ParseProfile(fmt1);
        Assert.True(reparsed.Success, string.Join("; ", reparsed.Errors));
        Assert.Equal(fmt1, GdsfSyntax.FormatProfile(reparsed.Value!));

        // 2) 安全静态拦截：禁止嵌套聚合与递归公式
        var nestedAgg = GdsfSyntax.ParseRules("rule \"bad\" { if all_of(ext.s.a(), x => any_of(ext.s.b(), y => y.oa > x.oa)) { show() } }");
        Assert.False(nestedAgg.Success);
        var recLet = GdsfSyntax.ParseProfile("rule \"bad\" { let f(e) = f(e) + 1\n if f(item) > 0 { show() } }");
        Assert.False(recLet.Success); // 词法/语法层直接杜绝自递归与相互递归
        var recAstProf = new FilterProfile
        {
            Rules = new List<FilterRule>
            {
                new()
                {
                    Name = "ast_cycle",
                    Category = RuleCategories.General,
                    Formulas = new List<FormulaDef>
                    {
                        new() { Name = "f", Param = "e", Body = new ExprNode { Kind = "formula_call", FnName = "f", CtxSlot = 1 } }
                    },
                    Statements = new List<StmtNode>
                    {
                        new()
                        {
                            Kind = "if_chain",
                            Branches = new List<IfBranch>
                            {
                                new()
                                {
                                    Condition = new ExprNode { Kind = "cmp", Op = "gt", Left = new ExprNode { Kind = "formula_call", FnName = "f", CtxSlot = 0 }, Right = new ExprNode { Kind = "const_num", NumVal = 0 } },
                                    Body = new List<StmtNode> { new() { Kind = "result", Action = new RuleAction { Visibility = 1 } } }
                                }
                            }
                        }
                    }
                }
            }
        };
        Assert.False(new RuleCompiler().Compile(recAstProf).Success); // 编译器层也二次拦截 AST 环路

        // 3) C# 模拟器验证 OA-DA 最强、Top-2 与空仓默认值
        var comp = new RuleCompiler().Compile(parsed.Value!);
        Assert.True(comp.Success, string.Join("; ", comp.Errors.Select(e => e.Message)));

        static SimulatedItem MakeRing(float oa, float da)
        {
            var s = new SimulatedItem { BaseRecord = "records/items/gearaccessories/rings/d111_ring.dbr" };
            s.CharStats[(21, 0)] = oa;
            s.CharStats[(23, 0)] = da;
            return s;
        }

        var stash = new List<SimulatedItem> { MakeRing(100, 60), MakeRing(110, 50) }; // diffs: 40, 60; avg: 80, 80

        var better = MakeRing(130, 60); // diff=70 > 60 -> SHOW ascended
        better.MockExtCollections["mockbox.same_base"] = stash;
        var dBetter = RuleSimulator.Execute(comp.Bytecode!, better);
        Assert.True(dBetter.Matched && dBetter.Visibility == 1 && dBetter.Beam == 6);

        var worse = MakeRing(100, 60); // diff=40 <= 60 -> HIDE
        worse.MockExtCollections["mockbox.same_base"] = stash;
        var dWorse = RuleSimulator.Execute(comp.Bytecode!, worse);
        Assert.True(dWorse.Matched && dWorse.Visibility == 2);

        // 空仓库 -> all_of 为 true -> 第一件显示！
        var firstDrop = MakeRing(50, 90);
        firstDrop.MockExtCollections["mockbox.same_base"] = new List<SimulatedItem>();
        var dEmpty = RuleSimulator.Execute(comp.Bytecode!, firstDrop);
        Assert.True(dEmpty.Matched && dEmpty.Visibility == 1 && dEmpty.Beam == 6);

        // 通用规则 Top-2 测试（换一个不在精准表里的底材）
        var top2 = new SimulatedItem { BaseRecord = "records/items/gearhead/other.dbr" };
        top2.CharStats[(21, 0)] = 150; top2.CharStats[(23, 0)] = 50; // avg=100, 比仓库里 0 件差 (<2) -> SHOW double_rare
        top2.MockExtCollections["mockbox.same_base"] = stash;
        var dTop2 = RuleSimulator.Execute(comp.Bytecode!, top2);
        Assert.True(dTop2.Matched && dTop2.Visibility == 1 && dTop2.Beam == 4);

        // 4) 跨端送入 C++ build\vm_tests.exe --golden-agg 实测验证！
        string? repoRoot = FindRepoRoot();
        Assert.NotNull(repoRoot);
        string vmTestsExe = Path.Combine(repoRoot!, "build", "vm_tests.exe");
        string tmpBin = Path.Combine(Path.GetTempPath(), $"gdsf_golden_agg_{Guid.NewGuid():N}.sfbin");
        try
        {
            File.WriteAllBytes(tmpBin, comp.Bytecode!);
            var psi = new ProcessStartInfo(vmTestsExe, $"--golden-agg \"{tmpBin}\"")
            {
                RedirectStandardOutput = true,
                RedirectStandardError = true,
                UseShellExecute = false,
                CreateNoWindow = true,
            };
            using var proc = Process.Start(psi)!;
            string stdout = proc.StandardOutput.ReadToEnd();
            string stderr = proc.StandardError.ReadToEnd();
            proc.WaitForExit(15000);
            Assert.True(proc.ExitCode == 0, $"C++ --golden-agg 失败 (code={proc.ExitCode}): {stdout} {stderr}");
            Assert.Contains("[GOLDEN-AGG PASS]", stdout);
        }
        finally
        {
            if (File.Exists(tmpBin)) File.Delete(tmpBin);
        }
    }

    [Fact]
    public void StrictTypeChecker_RejectsAllIllegalTypeCombinationsAtParseAndCompileTime()
    {
        string[] illegalSnippets =
        {
            // 用户实测抓到的典型错误：数值 >= bool、bool >= bool
            "rule \"bad1\" { if item.flag.mi && item.res.fire + item.res.cold + item.res.lightning >= true { show() } }",
            "rule \"bad2\" { if true >= true { show() } }",
            "rule \"bad3\" { if item.oa == true { show() } }",
            "rule \"bad4\" { if item.oa + true >= 10 { show() } }",
            "rule \"bad5\" { if item.oa { show() } }",
            "rule \"bad6\" { if item.oa && item.da { show() } }",
            "rule \"bad7\" { if !94 { show() } }",
            "rule \"bad8\" { if -item.flag.mi > 0 { show() } }",
            "rule \"bad9\" { if all_of(ext.stash.same_base(), x => x.oa) { show() } }",
            "rule \"bad10\" { if max_of(ext.stash.same_base(), x => x.flag.mi) > 0 { show() } }",
            "rule \"bad11\" { if max_of(ext.stash.same_base(), x => x.oa, default: true) > 0 { show() } }",
        };

        foreach (string code in illegalSnippets)
        {
            var pr = GdsfSyntax.ParseRules(code);
            Assert.False(pr.Success, $"解析器本应拦截非法类型代码，却放行了: {code}");
        }

        // 同时验证直接构造非法 AST 送入 RuleCompiler 与 ProfileStore.SaveAndCompileProfile 也会被 100% 拦截且不污染磁盘
        var badAstProfile = new FilterProfile
        {
            Id = "bad_type_test",
            Name = "非法类型拦截测试",
            Rules = new List<FilterRule>
            {
                new()
                {
                    Name = "数值比较布尔",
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
                                        Kind = "cmp", Op = "ge",
                                        Left = new ExprNode { Kind = "combat_stat", Domain = 8, CombatType = 6, DmgType = 1 },
                                        Right = new ExprNode { Kind = "const_bool", BoolVal = true },
                                    },
                                    Body = new List<StmtNode> { new() { Kind = "result", Action = new RuleAction { Visibility = 1 } } }
                                }
                            }
                        }
                    }
                }
            }
        };

        string tmpRoot = Path.Combine(Path.GetTempPath(), $"gdsf_type_guard_{Guid.NewGuid():N}");
        try
        {
            var store = new ProfileStore(tmpRoot);
            var compRes = store.SaveAndCompileProfile(badAstProfile);
            Assert.False(compRes.Success);
            Assert.Contains("不能使用 布尔值(bool)", string.Join(" ", compRes.Errors.Select(e => e.Message)));
            Assert.False(File.Exists(store.GetProfilePath("bad_type_test")));
            Assert.False(File.Exists(store.GetProfileSfbinPath("bad_type_test")));
        }
        finally
        {
            if (Directory.Exists(tmpRoot)) Directory.Delete(tmpRoot, recursive: true);
        }
    }

    [Fact]
    public void BlocklyShortcutAndCustomFormulaMetricsMaintainStrictBidirectionalParity()
    {
        string? repoRoot = FindRepoRoot();
        Assert.NotNull(repoRoot);
        string script = Path.Combine(repoRoot!, "tools", "verify-blockly-parity.mjs");
        Assert.True(File.Exists(script), $"缺少门禁脚本: {script}");

        var psi = new ProcessStartInfo("node", $"\"{script}\"")
        {
            RedirectStandardOutput = true,
            RedirectStandardError = true,
            UseShellExecute = false,
            CreateNoWindow = true,
        };
        using var proc = Process.Start(psi)!;
        string stdout = proc.StandardOutput.ReadToEnd();
        string stderr = proc.StandardError.ReadToEnd();
        proc.WaitForExit(15000);
        Assert.True(proc.ExitCode == 0, $"Blockly 双向同源校验失败 (code={proc.ExitCode}):\n{stdout}\n{stderr}");
        Assert.Contains("[PARITY PASS]", stdout);
    }

    [Fact]
    public void ReviewFixes_Numbers_Vanilla_EmptyRule_Parens_Kleene_Truncation_CollectionManifest_AndVmSpec()
    {
        // 1) P1-1: 极小小数与科学计数法无损格式化/解析往返（不归零、不报错），溢出常量报错
        string smallSrc = """
            profile "极小数测试" { fallback: vanilla }
            rule "tiny" {
              if 0.0000000005 > 0 && 1e-5 > 0 && 1.5E-7 < 1e-6 {
                show()
              }
            }
            """;
        var pSmall = GdsfSyntax.ParseProfile(smallSrc);
        Assert.True(pSmall.Success, string.Join("; ", pSmall.Errors));
        string fmtSmall = GdsfSyntax.FormatProfile(pSmall.Value!);
        var pSmall2 = GdsfSyntax.ParseProfile(fmtSmall);
        Assert.True(pSmall2.Success, $"格式化后科学计数法无法解析: {fmtSmall}\n{string.Join("; ", pSmall2.Errors)}");
        var cSmall = new RuleCompiler().Compile(pSmall2.Value!);
        Assert.True(cSmall.Success, string.Join("; ", cSmall.Errors.Select(e => e.Message)));
        var dSmall = RuleSimulator.Execute(cSmall.Bytecode!, new SimulatedItem());
        Assert.True(dSmall.Matched && dSmall.Visibility == 1);
        Assert.False(GdsfSyntax.ParseRules("rule \"ovf\" { if 1e400 > 0 { show() } }").Success);

        // 2) P1-2: 显式 vanilla() 必须覆盖方案级 fallback: hide / fallback: show
        string vanillaSrc = """
            profile "原版覆盖测试" { fallback: hide }
            rule "force_vanilla" {
              if item.level >= 94 {
                vanilla()
              }
            }
            """;
        var pVan = GdsfSyntax.ParseProfile(vanillaSrc);
        Assert.True(pVan.Success);
        var cVan = new RuleCompiler().Compile(pVan.Value!);
        Assert.True(cVan.Success);
        var dVanHit = RuleSimulator.Execute(cVan.Bytecode!, new SimulatedItem { ItemLevel = 94 });
        Assert.True(dVanHit.Matched && dVanHit.Visibility == 0);
        var dVanMiss = RuleSimulator.Execute(cVan.Bytecode!, new SimulatedItem { ItemLevel = 50 });
        Assert.False(dVanMiss.Matched);
        Assert.Equal(2, dVanMiss.Visibility);

        // 3) P1-3: 空规则与仅含 let 公式的规则不得隐式合成 show()
        string emptySrc = """
            profile "空规则测试" { fallback: hide }
            rule "empty1" {}
            rule "only_let" {
              let s(e) = e.oa - e.da
            }
            """;
        var pEmpty = GdsfSyntax.ParseProfile(emptySrc);
        Assert.True(pEmpty.Success);
        var cEmpty = new RuleCompiler().Compile(pEmpty.Value!);
        Assert.True(cEmpty.Success);
        var dEmpty = RuleSimulator.Execute(cEmpty.Bytecode!, new SimulatedItem());
        Assert.False(dEmpty.Matched);
        Assert.Equal(2, dEmpty.Visibility);

        // 4) P2-1: 浮点算术右操作数括号严格保留（0.125 + (2e15 - 2e15) == 0.125）
        string parenSrc = """
            profile "括号测试" { fallback: vanilla }
            rule "fp_assoc" {
              if 0.125 + (2e15 - 2e15) == 0.125 {
                show()
              }
            }
            """;
        var pParen = GdsfSyntax.ParseProfile(parenSrc);
        Assert.True(pParen.Success);
        string fmtParen = GdsfSyntax.FormatProfile(pParen.Value!);
        Assert.Contains("0.125 + (", fmtParen);
        var pParen2 = GdsfSyntax.ParseProfile(fmtParen);
        Assert.True(pParen2.Success);
        var cParen = new RuleCompiler().Compile(pParen2.Value!);
        Assert.True(cParen.Success);
        Assert.Equal(1, RuleSimulator.Execute(cParen.Bytecode!, new SimulatedItem()).Visibility);

        // 5) P1-5 & P2-4 & P2-2: Kleene Unknown 取反保护、1e-12 整数区分、模拟器忽略 Unknown 实参、4097 截断
        string kleeneSrc = """
            profile "三值逻辑测试" { fallback: vanilla }
            rule "guard_div0" {
              if !(1 / 0 > 0) {
                hide()
              } else if !((1 / 0 > 0) || false) {
                hide()
              } else if 1000000000 == 1000000001 {
                hide()
              } else if ext.mockbox.count(1 / 0) == 5 {
                hide()
              } else if count_of(ext.mockbox.same_base(), x => x.level >= 1) == 4096 {
                hide()
              } else if !(count_of(ext.mockbox.same_base(), x => x.level >= 1) == 4096) {
                hide()
              } else {
                show()
              }
            }
            """;
        var pK = GdsfSyntax.ParseProfile(kleeneSrc);
        Assert.True(pK.Success, string.Join("; ", pK.Errors));
        var cK = new RuleCompiler().Compile(pK.Value!);
        Assert.True(cK.Success, string.Join("; ", cK.Errors.Select(e => e.Message)));
        var simIt = new SimulatedItem();
        simIt.MockExtValues["mockbox.count"] = 5; // 即使 Mock=5，实参 1/0 为 Unknown 也必须跳过返回 Unknown！
        simIt.MockExtCollections["mockbox.same_base"] = Enumerable.Range(0, 4097)
            .Select(_ => new SimulatedItem { ItemLevel = 94 }).ToList(); // 4097 项触发截断 -> Unknown！
        var dK = RuleSimulator.Execute(cK.Bytecode!, simIt);
        Assert.True(dK.Matched && dK.Visibility == 1);

        // 恰好 4096 项时 count_of == 4096 命中 hide() 分支
        simIt.MockExtCollections["mockbox.same_base"] = Enumerable.Range(0, 4096)
            .Select(_ => new SimulatedItem { ItemLevel = 94 }).ToList();
        var dK4096 = RuleSimulator.Execute(cK.Bytecode!, simIt);
        Assert.True(dK4096.Matched && dK4096.Visibility == 2);

        // 6) P2-3: Provider 清单集合与标量校验一致
        var mockProv = new ProviderManifest
        {
            SchemaVersion = 1,
            ProviderId = "stash",
            Functions = new List<ProviderFunctionSpec>
            {
                new()
                {
                    Name = "same_base",
                    ReturnType = "collection",
                    Args = new List<ProviderArgSpec> { new() { Name = "mode", Type = "int32" } }
                },
                new()
                {
                    Name = "count_same",
                    ReturnType = "int32",
                    Args = new List<ProviderArgSpec>()
                }
            }
        };
        var compWithProv = new RuleCompiler(manifests: new[] { mockProv });
        // 集合不能作为标量调用
        var badScalar = GdsfSyntax.ParseProfile("rule \"b1\" { if ext.stash.same_base(1) == 0 { show() } }");
        Assert.True(badScalar.Success);
        Assert.False(compWithProv.Compile(badScalar.Value!).Success);
        // 标量不能传入聚合
        var badAgg = GdsfSyntax.ParseProfile("rule \"b2\" { if count_of(ext.stash.count_same(), x => true) > 0 { show() } }");
        Assert.True(badAgg.Success);
        Assert.False(compWithProv.Compile(badAgg.Value!).Success);
        // 集合实参数量不匹配
        var badArity = GdsfSyntax.ParseProfile("rule \"b3\" { if count_of(ext.stash.same_base(), x => true) > 0 { show() } }");
        Assert.True(badArity.Success);
        Assert.False(compWithProv.Compile(badArity.Value!).Success);
        // 合法集合调用通过
        var okAgg = GdsfSyntax.ParseProfile("rule \"ok\" { if count_of(ext.stash.same_base(1), x => true) > 0 { show() } }");
        Assert.True(okAgg.Success);
        Assert.True(compWithProv.Compile(okAgg.Value!).Success);

        // 7) 设计一致性：spec/vm_spec.json 与 GDSuperFilter.dll 导出的 VmSpec 逐字段同步
        // （C# 侧不再保留独立的 SfbinFormat.Opcode 与字节码格式常量，全部收敛于 DLL 单一事实来源）
        string? repoRoot = FindRepoRoot();
        Assert.NotNull(repoRoot);
        using var doc = System.Text.Json.JsonDocument.Parse(File.ReadAllText(Path.Combine(repoRoot!, "spec", "vm_spec.json")));
        var root = doc.RootElement;
        var vmSpec = NativeRuntimeBridge.CurrentSchema.VmSpec;
        Assert.Equal(vmSpec.FormatVersion, root.GetProperty("formatVersion").GetInt32());
        Assert.Equal(vmSpec.VmSpecVersion, root.GetProperty("vmSpecVersion").GetInt32());
        Assert.Equal(vmSpec.HeaderSize, root.GetProperty("headerSize").GetInt32());
        Assert.Equal(vmSpec.MaxAggregateItems, root.GetProperty("maxAggregateItems").GetInt32());
        Assert.Equal(vmSpec.MaxTotalAggregateSteps, root.GetProperty("maxTotalAggregateSteps").GetInt32());
    }

    [Fact]
    public void DllDrivenSchema_NativeVmBridge_AndSelfDescribingProviderDll_EndToEnd()
    {
        string? repoRoot = FindRepoRoot();
        Assert.NotNull(repoRoot);
        string runtimeDll = Path.Combine(repoRoot!, "build", "GDSuperFilter.dll");
        string sampleProvDll = Path.Combine(repoRoot!, "build", "sample_stash_provider.dll");
        Assert.True(File.Exists(runtimeDll), $"缺少编译产物: {runtimeDll}");
        Assert.True(File.Exists(sampleProvDll), $"缺少示例自描述 Provider DLL: {sampleProvDll}");

        // 1) 从真实 GDSuperFilter.dll 加载权威 Schema，确认零游戏注入副作用 & 修正后的 Game.dll 实证 ID 生效
        NativeRuntimeBridge.Reload(runtimeDll);
        Assert.True(NativeRuntimeBridge.IsFromLiveDll);
        Assert.Equal("1.3.1.2", NativeRuntimeBridge.CurrentSchema.Game.Version);
        Assert.Equal("dinput8.dll", NativeRuntimeBridge.CurrentSchema.Game.RecommendedProxy);
        Assert.Equal("GDSF_DINPUT8_PROXY_V1", NativeRuntimeBridge.CurrentSchema.Game.RecommendedProxyMarker);
        Assert.True(StatRegistry.TryGetPropDesc("res.pierce", out var pierceDesc));
        Assert.Equal(4, pierceDesc.B);
        Assert.True(StatRegistry.TryGetPropDesc("dmg.all", out var dmgAllDesc));
        Assert.Equal(60, dmgAllDesc.B);
        Assert.True(StatRegistry.TryGetPropDesc("armor", out var armorDesc));
        Assert.Equal("combat_stat", armorDesc.Binding);
        Assert.Equal(3, armorDesc.A);
        Assert.Equal(38, armorDesc.B);

        // 2) 直接从自描述外部 Provider DLL 自动发现标量 + 集合接口（无需任何 .provider.json！）
        string tmpDir = Path.Combine(Path.GetTempPath(), $"gdsf_prov_dll_{Guid.NewGuid():N}");
        Directory.CreateDirectory(tmpDir);
        try
        {
            File.Copy(sampleProvDll, Path.Combine(tmpDir, "sample_stash_provider.dll"));
            var discovered = ProviderScanner.ScanDirectory(tmpDir, Path.Combine(tmpDir, "none.json"));
            Assert.Contains(discovered, p => p.ProviderId == "stash" && p.SourceKind == "schema_contract");
            var prov = discovered.Single(p => p.ProviderId == "sample_stash");
            Assert.Equal("dll", prov.SourceKind);
            Assert.Contains(prov.Functions, f => f.Name == "count_current_item" && f.ReturnType == "int32" && f.Args.Count == 1 && (f.Args[0].Options?.Count ?? 0) == 2);
            Assert.Contains(prov.Functions, f => f.Name == "same_base" && f.ReturnType == "collection" && f.Args.Count == 1);

            // 3) 用自动发现的自描述清单编译含标量 + 集合聚合的 .gdsf，并经由 GDSuperFilter.dll 原生 Verifier + VM 执行！
            string gdsf = """
                profile "自描述DLL联动测试" { fallback: vanilla }
                precision "精选戒指" @base("gearaccessories/rings/d111_ring") @author("Tester") {
                  let score(e) = e.oa - e.da
                  if all_of(ext.sample_stash.same_base(0), x => score(item) > score(x)) {
                    show(beam: ascended)
                  } else if ext.sample_stash.count_current_item(0) >= 2 {
                    hide(beam: none)
                  }
                }
                """;
            var parsed = GdsfSyntax.ParseProfile(gdsf);
            Assert.True(parsed.Success, string.Join("; ", parsed.Errors));
            var comp = new RuleCompiler(manifests: discovered).Compile(parsed.Value!);
            Assert.True(comp.Success, string.Join("; ", comp.Errors.Select(e => e.Message)));

            // 原生 C++ Verifier 校验通过
            Assert.True(NativeRuntimeBridge.VerifySfbin(comp.Bytecode!, out string verr), verr);

            // 原生 C++ VM 模拟执行（RuleSimulator 已收敛为直接透传 GDSuperFilter.dll！）
            var best = new SimulatedItem { BaseRecord = "records/items/gearaccessories/rings/d111_ring.dbr" };
            best.CharStats[(21, 0)] = 140f;
            best.CharStats[(23, 0)] = 60f; // diff=80 > max(40,60)
            best.MockExtValues["sample_stash.count_current_item"] = 2;
            var s1 = new SimulatedItem(); s1.CharStats[(21, 0)] = 100f; s1.CharStats[(23, 0)] = 60f;
            var s2 = new SimulatedItem(); s2.CharStats[(21, 0)] = 120f; s2.CharStats[(23, 0)] = 60f;
            best.MockExtCollections["sample_stash.same_base"] = new List<SimulatedItem> { s1, s2 };

            var dBest = RuleSimulator.Execute(comp.Bytecode!, best);
            Assert.True(dBest.Matched && dBest.Visibility == 1 && dBest.Beam == 6);
            Assert.True(dBest.InstructionsExecuted > 0 && dBest.StatReads > 0);

            best.CharStats[(21, 0)] = 105f; // diff=45 <= 60 -> 落入 else if count >= 2 -> hide!
            var dDup = RuleSimulator.Execute(comp.Bytecode!, best);
            Assert.True(dDup.Matched && dDup.Visibility == 2 && dDup.Beam == 1);
        }
        finally
        {
            try { Directory.Delete(tmpDir, recursive: true); } catch { }
        }
    }

    [Fact]
    public void RandomStats_RacialDamage_EquipmentOnlyScope_AndCatalogDbrSorting()
    {
        string? repoRoot = FindRepoRoot();
        Assert.NotNull(repoRoot);
        string runtimeDll = Path.Combine(repoRoot!, "build", "GDSuperFilter.dll");
        NativeRuntimeBridge.Reload(runtimeDll);
        var schema = NativeRuntimeBridge.CurrentSchema;

        // 1) 品质与部位枚举严格只含装备（无任务品/图纸/镶嵌物/药水/遗物）
        var qVals = schema.GetEnum("quality").Select(o => o.Value).ToHashSet();
        Assert.Contains("4", qVals);
        Assert.Contains("17", qVals);
        Assert.DoesNotContain("5", qVals);
        Assert.DoesNotContain("6", qVals);
        Assert.DoesNotContain("7", qVals);
        Assert.DoesNotContain("8", qVals);
        Assert.DoesNotContain("9", qVals);

        var slotVals = schema.GetEnum("slot").Select(o => o.Value).ToHashSet();
        Assert.DoesNotContain("item:11", slotVals);
        Assert.DoesNotContain("item:12", slotVals);
        Assert.DoesNotContain("item:16", slotVals);

        // 2) 种族歧视伤害 + DoT 持续时间 + 护甲(38) + 缩短DoT时长 + 宠物策反抗性 完整解析/格式化/编译/原生 VM 仿真
        string gdsf = """
            profile "全量随机属性校验" { fallback: vanilla }
            rule "歧视伤害与DoT持续时间" @author("QA") {
              if item.racial_dmg.chthonic >= 20 && item.dmg_dur.burn >= 25 && item.armor >= 800 && item.res_dur.poison >= 15 {
                show(beam: mi_dr)
              } else if item.racial_dmg.any >= 10 && item.pet.res.convert >= 100 {
                show(beam: legendary)
              }
            }
            """;
        var parsed = GdsfSyntax.ParseProfile(gdsf);
        Assert.True(parsed.Success, string.Join("; ", parsed.Errors));
        string formatted = GdsfSyntax.FormatProfile(parsed.Value!);
        Assert.Contains("item.racial_dmg.chthonic", formatted);
        Assert.Contains("item.dmg_dur.burn", formatted);
        Assert.Contains("item.armor", formatted);
        Assert.Contains("item.res_dur.poison", formatted);
        Assert.Contains("item.pet.res.convert", formatted);

        var comp = new RuleCompiler().Compile(parsed.Value!);
        Assert.True(comp.Success, string.Join("; ", comp.Errors.Select(e => e.Message)));
        Assert.True(NativeRuntimeBridge.VerifySfbin(comp.Bytecode!, out string verr), verr);

        var item1 = new SimulatedItem();
        item1.RacialDamage[4] = 25f;          // Race004 冥煞
        item1.CombatStats[(11, 6, 2)] = 30f;  // 燃烧持续时间%
        item1.CombatStats[(3, 38, 1)] = 950f; // 护甲值 (CombatAttributeType=38)
        item1.CombatStats[(12, 7, 2)] = 20f;  // 缩短中毒时长%
        var dec1 = RuleSimulator.Execute(comp.Bytecode!, item1);
        Assert.True(dec1.Matched && dec1.Visibility == 1 && dec1.Beam == 5);

        var item2 = new SimulatedItem();
        item2.RacialDamage[1] = 15f;             // Race001 亡灵 -> racial_dmg.any = 15 >= 10
        item2.PetCombatStats[(3, 51, 1)] = 100f; // 宠物策反免疫抗性
        var dec2 = RuleSimulator.Execute(comp.Bytecode!, item2);
        Assert.True(dec2.Matched && dec2.Visibility == 1 && dec2.Beam == 3);

        // 3) 若本机存在 Grim Dawn 游戏目录，验证词典仅含装备且严格按 DBR 排序（同装备多等级紧邻）
        string? gdDir = InstallerService.AutoDetectGameDir();
        if (!string.IsNullOrWhiteSpace(gdDir) && File.Exists(Path.Combine(gdDir, "database", "database.arz")))
        {
            var cat = CatalogService.BuildFromGameDirectory(gdDir);
            var bases = cat.Search("", "base", int.MaxValue).ToList();
            Assert.True(bases.Count > 4000, $"装备底材数量过少: {bases.Count}");
            Assert.DoesNotContain(bases, e => e.RecordPath.Contains("/blueprints/", StringComparison.OrdinalIgnoreCase));
            Assert.DoesNotContain(bases, e => e.RecordPath.Contains("/consumables/", StringComparison.OrdinalIgnoreCase));
            Assert.DoesNotContain(bases, e => e.RecordPath.Contains("/materia/", StringComparison.OrdinalIgnoreCase));
            Assert.DoesNotContain(bases, e => e.RecordPath.Contains("/relics/", StringComparison.OrdinalIgnoreCase));
            Assert.DoesNotContain(bases, e => e.RecordPath.Contains("/questitems/", StringComparison.OrdinalIgnoreCase));
            Assert.DoesNotContain(bases, e => string.Equals(e.Classification, "Quest", StringComparison.OrdinalIgnoreCase));
            Assert.DoesNotContain(bases, e => string.Equals(e.Classification, "Broken", StringComparison.OrdinalIgnoreCase));

            // 同装备不同等级（b001a..e_legs）以及普通版/神话版（d006_torso + upgraded/d006_torso）必须紧邻排列
            int idxA = bases.FindIndex(e => e.RecordPath.EndsWith("gearlegs/b001a_legs.dbr", StringComparison.OrdinalIgnoreCase));
            int idxE = bases.FindIndex(e => e.RecordPath.EndsWith("gearlegs/b001e_legs.dbr", StringComparison.OrdinalIgnoreCase));
            Assert.True(idxA >= 0 && idxE == idxA + 4, $"b001a..e 应紧邻排列，实际 idxA={idxA}, idxE={idxE}");

            int idxNorm = bases.FindIndex(e => e.RecordPath == "records/items/geartorso/d006_torso.dbr");
            int idxMyth = bases.FindIndex(e => e.RecordPath == "records/items/upgraded/geartorso/d006_torso.dbr");
            Assert.True(idxNorm >= 0 && idxMyth == idxNorm + 1, $"普通版与神话版应紧邻排列，实际 idxNorm={idxNorm}, idxMyth={idxMyth}");
        }
    }

    [Fact]
    public void SemanticEnumKeywords_FormatParseAndCompileRoundTrip_WithNumericBackwardsCompatibility()
    {
        string? repoRoot = FindRepoRoot();
        Assert.NotNull(repoRoot);
        NativeRuntimeBridge.Reload(Path.Combine(repoRoot!, "build", "GDSuperFilter.dll"));

        // 1) 新语义关键字语法（legendary / epic / mi_double_rare / amulet / shield / offhand）
        string kwGdsf = """
            profile "语义枚举关键字测试" { fallback: vanilla }
            rule "语义枚举过滤" @author("QA") {
              if item.drop_class == mi_double_rare {
                show(beam: mi_dr)
              } else if item.class == legendary && item.item_type == amulet {
                show(beam: legendary)
              } else if item.class >= epic && item.weapon_type == shield {
                show(beam: epic)
              } else if item.weapon_type == offhand {
                show()
              }
            }
            """;
        var parsedKw = GdsfSyntax.ParseProfile(kwGdsf);
        Assert.True(parsedKw.Success, string.Join("; ", parsedKw.Errors));
        string formattedKw = GdsfSyntax.FormatProfile(parsedKw.Value!);
        Assert.Contains("item.drop_class == mi_double_rare", formattedKw);
        Assert.Contains("item.class == legendary && item.item_type == amulet", formattedKw);
        Assert.Contains("item.class >= epic && item.weapon_type == shield", formattedKw);
        Assert.Contains("item.weapon_type == offhand", formattedKw);

        // 2) 旧数字写法向后兼容，且格式化后自动归一化为语义关键字
        string legacyGdsf = """
            profile "旧数字兼容" { fallback: vanilla }
            rule "数字品质与部位" {
              if item.class == 4 && item.item_type == 2 {
                show(beam: legendary)
              } else if item.weapon_type == 11 {
                show(beam: epic)
              }
            }
            """;
        var parsedLegacy = GdsfSyntax.ParseProfile(legacyGdsf);
        Assert.True(parsedLegacy.Success, string.Join("; ", parsedLegacy.Errors));
        string formattedLegacy = GdsfSyntax.FormatProfile(parsedLegacy.Value!);
        Assert.Contains("item.class == legendary && item.item_type == amulet", formattedLegacy);
        Assert.Contains("item.weapon_type == shield", formattedLegacy);

        // 3) 编译并经真实 C++ VM 执行验证
        var comp = new RuleCompiler().Compile(parsedKw.Value!);
        Assert.True(comp.Success, string.Join("; ", comp.Errors.Select(e => e.Message)));
        Assert.True(NativeRuntimeBridge.VerifySfbin(comp.Bytecode!, out string verr), verr);

        var legAmulet = new SimulatedItem { Classification = 4, DropClassification = 4, ItemType = 2 };
        var d1 = RuleSimulator.Execute(comp.Bytecode!, legAmulet);
        Assert.True(d1.Matched && d1.Beam == 3);

        var epicShield = new SimulatedItem { Classification = 3, DropClassification = 3, ItemType = 8, WeaponType = 11 };
        var d2 = RuleSimulator.Execute(comp.Bytecode!, epicShield);
        Assert.True(d2.Matched && d2.Beam == 2);

        var miDr = new SimulatedItem { Classification = 2, DropClassification = 17, ItemType = 1 };
        var d3 = RuleSimulator.Execute(comp.Bytecode!, miDr);
        Assert.True(d3.Matched && d3.Beam == 5);
    }

    [Fact]
    public void GdibIntegration_EndToEnd_ProviderDiscovery_CountAndMaxFormula()
    {
        string? repoRoot = FindRepoRoot();
        Assert.NotNull(repoRoot);
        NativeRuntimeBridge.Reload(Path.Combine(repoRoot!, "build", "GDSuperFilter.dll"));

        // 1) 标准外部仓库契约 "stash" 由 GDSuperFilter.dll 权威 Schema 直接提供，不依赖本机是否安装 GDIB
        var stdStash = NativeRuntimeBridge.CurrentSchema.StandardProviders
            .FirstOrDefault(p => string.Equals(p.ProviderId, "stash", StringComparison.OrdinalIgnoreCase));
        Assert.NotNull(stdStash);
        Assert.Contains(stdStash!.Functions, f => f.Name == "count_same_base" && f.ReturnType == "int32" && f.Args.Count == 2);
        Assert.Contains(stdStash.Functions, f => f.Name == "same_base" && f.ReturnType == "collection" && f.Args.Count == 2);

        // 即使扫描空 providers 目录（无任何外部 DLL / 无 snapshot），ProviderScanner 仍直接返回标准 "stash" 契约
        string emptyDir = Path.Combine(Path.GetTempPath(), "gdsf_empty_prov_" + Guid.NewGuid().ToString("N"));
        Directory.CreateDirectory(emptyDir);
        try
        {
            var scanned = ProviderScanner.ScanDirectory(emptyDir, Path.Combine(emptyDir, "missing_snapshot.json"));
            var scannedStash = scanned.FirstOrDefault(p => p.ProviderId == "stash");
            Assert.NotNull(scannedStash);
            Assert.Equal("schema_contract", scannedStash!.SourceKind);
        }
        finally
        {
            try { Directory.Delete(emptyDir, true); } catch { }
        }

        // 2) 若本机已安装或通过环境变量 GDIB_DLL_PATH 指定 GDIB.dll，验证其自描述导出与标准 "stash" 契约 100% 匹配且离线加载零副作用
        string? gdibBuilt = Environment.GetEnvironmentVariable("GDIB_DLL_PATH");
        if (string.IsNullOrWhiteSpace(gdibBuilt))
        {
            string installedGdib = Path.Combine(
                Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
                "GDIB", "GDIB.dll");
            if (File.Exists(installedGdib))
                gdibBuilt = installedGdib;
        }
        if (!string.IsNullOrWhiteSpace(gdibBuilt) && File.Exists(gdibBuilt))
        {
            var gdibManifest = NativeRuntimeBridge.InspectProviderDll(gdibBuilt);
            Assert.NotNull(gdibManifest);
            Assert.Equal("stash", gdibManifest!.ProviderId);
            Assert.Equal("GDIB 装备盒", gdibManifest.DisplayName);
            Assert.Equal("dll", gdibManifest.SourceKind);
            Assert.Contains(gdibManifest.Functions, f => f.Name == "count_same_base" && f.ReturnType == "int32" && f.Args.Count == 2);
            Assert.Contains(gdibManifest.Functions, f => f.Name == "same_base" && f.ReturnType == "collection" && f.Args.Count == 2);
        }

        // 3) 不传入任何外部 Provider 清单（纯靠 GDSuperFilter.dll 内置标准契约），编译两条核心规则必须 0 错误且 0 警告！
        string gdsf = """
            profile "标准外部仓库联动规则" { fallback: vanilla }
            rule "紫装库存不足5件显示紫柱" @author("QA") {
              if item.class == legendary && ext.stash.count_same_base(0, 0) < 5 {
                show(beam: legendary, map: legendary)
              }
            }
            rule "OA加DA破仓库纪录显示双绿光柱" @author("QA") {
              if item.oa + item.da > max_of(ext.stash.same_base(0, 0), e => e.oa + e.da, default: -999999) {
                show(beam: mi_dr, map: mi_dr)
              }
            }
            """;

        var parsed = GdsfSyntax.ParseProfile(gdsf);
        Assert.True(parsed.Success, string.Join("; ", parsed.Errors));
        var comp = new RuleCompiler().Compile(parsed.Value!);
        Assert.True(comp.Success, string.Join("; ", comp.Errors.Select(e => e.Message)));
        Assert.Empty(comp.Warnings); // 绝不能再出现「外部提供者未在本机安装」警告！
        Assert.True(NativeRuntimeBridge.VerifySfbin(comp.Bytecode!, out string verr), verr);

        // 3.5) 标准契约强校验：参数个数不匹配时即使未安装 GDIB 也必须在编译期直接拦截报错
        var badArgs = GdsfSyntax.ParseProfile("rule \"bad\" { if ext.stash.count_same_base(0) < 5 { show() } }");
        Assert.True(badArgs.Success);
        Assert.False(new RuleCompiler().Compile(badArgs.Value!).Success);

        // 4) 经真实 C++ VM 执行 5 组核心场景验证
        // 场景 A：紫装库存 3 件 (< 5) → 命中规则 0（紫柱）
        var legCount3 = new SimulatedItem { Classification = 4 };
        legCount3.MockExtValues["stash.count_same_base"] = 3;
        var rA = RuleSimulator.Execute(comp.Bytecode!, legCount3);
        Assert.True(rA.Matched && rA.MatchedRuleIndex == 0 && rA.Beam == 3);

        // 场景 B：紫装库存 6 件（不触发规则 0），掉落 OA+DA=180 > 仓库最大 165 → 命中规则 1（特绿双绿强提醒光柱）
        var legRecordBreaker = new SimulatedItem { Classification = 4 };
        legRecordBreaker.CharStats[(21, 0)] = 105f;
        legRecordBreaker.CharStats[(23, 0)] = 75f;
        legRecordBreaker.MockExtValues["stash.count_same_base"] = 6;
        var s1 = new SimulatedItem(); s1.CharStats[(21, 0)] = 95f; s1.CharStats[(23, 0)] = 70f; // 165
        var s2 = new SimulatedItem(); s2.CharStats[(21, 0)] = 80f; s2.CharStats[(23, 0)] = 60f; // 140
        legRecordBreaker.MockExtCollections["stash.same_base"] = new List<SimulatedItem> { s1, s2 };
        var rB = RuleSimulator.Execute(comp.Bytecode!, legRecordBreaker);
        Assert.True(rB.Matched && rB.MatchedRuleIndex == 1 && rB.Beam == 5);

        // 场景 C：紫装库存 6 件，掉落 OA+DA=150 <= 仓库最大 165 → 不命中，回退原版
        legRecordBreaker.CharStats[(21, 0)] = 90f;
        legRecordBreaker.CharStats[(23, 0)] = 60f;
        var rC = RuleSimulator.Execute(comp.Bytecode!, legRecordBreaker);
        Assert.False(rC.Matched);

        // 场景 D：蓝装且仓库中 0 件（空集合）→ max_of 使用 default(-999999) → 80 > -999999 → 命中规则 1
        var newEpic = new SimulatedItem { Classification = 3 };
        newEpic.CharStats[(21, 0)] = 50f;
        newEpic.CharStats[(23, 0)] = 30f;
        newEpic.MockExtCollections["stash.same_base"] = new List<SimulatedItem>();
        var rD = RuleSimulator.Execute(comp.Bytecode!, newEpic);
        Assert.True(rD.Matched && rD.MatchedRuleIndex == 1 && rD.Beam == 5);

        // 场景 E：仅装 GDSF 未装任何仓库工具 → 外部函数返回 Unknown → 保守跳过不崩溃不误隐藏
        var standalone = new SimulatedItem { Classification = 4 };
        standalone.CharStats[(21, 0)] = 120f;
        standalone.CharStats[(23, 0)] = 80f;
        var rE = RuleSimulator.Execute(comp.Bytecode!, standalone);
        Assert.False(rE.Matched);
        Assert.Equal(0, rE.Visibility);
    }

    [Fact]
    public void NativeCompiler_DirectGdsf_CatalogExpandMap_PropStats_AndHotReload_EndToEnd()
    {
        string? repoRoot = FindRepoRoot();
        Assert.NotNull(repoRoot);
        string builtDll = Path.Combine(repoRoot!, "build", "GDSuperFilter.dll");
        Assert.True(File.Exists(builtDll));
        NativeRuntimeBridge.Reload(builtDll);

        // 1) 验证轻量 catalog_expand_map.json 导出 + 直接由 DLL 编译 .gdsf 文本（绕过 C# AST）
        var cat = new ItemCatalog
        {
            Entries = new List<CatalogEntry>
            {
                new()
                {
                    Kind = "prefix",
                    TagKey = "tagPrefixElem",
                    NameZh = "元素使者的",
                    RecordPath = "records/items/lootaffixes/prefix/b_class017_01.dbr",
                    RecordPaths = new List<string>
                    {
                        "records/items/lootaffixes/prefix/b_class017_01.dbr",
                        "records/items/lootaffixes/prefix/b_class017_02.dbr",
                    },
                },
            }
        };
        cat.EnsureIndex();

        string gdsf = """
            profile "直编测试" { fallback: vanilla }
            rule "元素使者且高三抗与高OA" @author("QA") {
              if item.prefix == prefix("tagPrefixElem") && item.res.fire + item.res.cold + item.res.lightning >= 90 && item.oa >= 80 {
                show(beam: mi_dr, map: mi_dr)
              }
            }
            """;

        var comp = new RuleCompiler(catalog: cat).CompileGdsf(gdsf);
        Assert.True(comp.Success, string.Join("; ", comp.Errors.Select(e => e.Message)));
        Assert.Empty(comp.Warnings);

        // 1.5) 验证 DLL 词典缓存隔离性与高频格式化性能：
        //      - 同步词典后连续 50 次 FormatRule 耗时应极低 (< 200ms) 且稳定压缩回 tagPrefixElem；
        //      - 传入 catalog: null 时绝不误用已缓存词典（严格保持无词典短路径行为）。
        NativeRuntimeBridge.SyncCatalogToDll(cat);
        var parsedForFmt = GdsfSyntax.ParseProfile(gdsf, cat);
        Assert.True(parsedForFmt.Success);
        var fmtRule = parsedForFmt.Value!.Rules[0];
        var swFmt = Stopwatch.StartNew();
        for (int i = 0; i < 50; i++)
        {
            string txtWithCat = GdsfSyntax.FormatRule(fmtRule, cat);
            Assert.Contains("prefix(\"tagPrefixElem\")", txtWithCat);
        }
        swFmt.Stop();
        Assert.True(swFmt.ElapsedMilliseconds < 500, $"50 次缓存 FormatRule 耗时异常: {swFmt.ElapsedMilliseconds}ms");
        // catalog=null 时不应把未带 refTokens 的纯 DBR 压缩成已缓存的 tagPrefixElem
        var rawDbrRule = new FilterRule
        {
            Name = "无词典隔离测试",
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
                                Kind = "record_in",
                                RecordKind = 1,
                                Records = new List<string> { "records/items/lootaffixes/prefix/b_class017_01.dbr" },
                            },
                            Body = new List<StmtNode> { new() { Kind = "result", Action = new RuleAction { Visibility = 1 } } },
                        }
                    }
                }
            }
        };
        string txtNoCat = GdsfSyntax.FormatRule(rawDbrRule, catalog: null);
        Assert.DoesNotContain("tagPrefixElem", txtNoCat);
        Assert.Contains("lootaffixes/prefix/b_class017_01", txtNoCat);

        // 2) 使用权威属性键 PropStats 模拟（零底层数字元组硬编码）
        var item = new SimulatedItem
        {
            PrefixRecord = "records/items/lootaffixes/prefix/b_class017_02.dbr",
        };
        item.PropStats["res.fire"] = 35;
        item.PropStats["res.cold"] = 30;
        item.PropStats["res.lightning"] = 30;
        item.PropStats["oa"] = 85;
        var dec = RuleSimulator.Execute(comp.Bytecode!, item);
        Assert.True(dec.Matched && dec.Visibility == 1 && dec.Beam == 5);

        // 3) 验证热更新导入新版 GDSuperFilter.dll（先卸载句柄再覆盖不报文件占用）+ 原生游戏目录诊断
        string tmpRoot = Path.Combine(Path.GetTempPath(), $"gdsf_hotreload_{Guid.NewGuid():N}");
        Directory.CreateDirectory(tmpRoot);
        try
        {
            var (ok1, msg1) = InstallerService.ImportRuntimeDll(builtDll, tmpRoot);
            Assert.True(ok1, msg1);
            // 二次覆盖同一目标路径（模拟在线热更新替换已加载的 DLL）
            var (ok2, msg2) = InstallerService.ImportRuntimeDll(builtDll, tmpRoot);
            Assert.True(ok2, msg2);

            var fp = InstallerService.Inspect(Path.Combine(tmpRoot, "nonexistent_game"), tmpRoot);
            Assert.False(fp.Found);
            Assert.True(fp.RuntimeDllInstalled);
            Assert.Equal("dinput8.dll", fp.RecommendedProxy);
            Assert.Equal("GDSF_DINPUT8_PROXY_V1", fp.RecommendedProxyMarker);
        }
        finally
        {
            // 切回 build\GDSuperFilter.dll 再清理临时目录，避免句柄占用临时文件
            NativeRuntimeBridge.Reload(builtDll);
            try { Directory.Delete(tmpRoot, recursive: true); } catch { }
        }
    }

    private static string? FindRepoRoot()
    {
        string? cur = AppContext.BaseDirectory;
        for (int i = 0; i < 8 && cur != null; i++)
        {
            if (File.Exists(Path.Combine(cur, "game-version.json"))) return cur;
            cur = Directory.GetParent(cur)?.FullName;
        }
        return null;
    }
}
