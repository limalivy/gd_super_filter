(function () {
  'use strict';

  let workspace = null;
  let suppressEvents = false;
  let emitDebounceTimer = null;
  let pendingEvMeta = '';
  let schemaStandardProviders = [];
  let extraDynamicProviders = [];
  let registeredProviders = [];
  let runtimeSchema = null;
  const providerFnMap = new Map();
  const propDescByKey = new Map();
  const propKeyBySig = new Map();
  const raceIdToPropKey = new Map();
  const propKeyToRaceId = new Map();

  // ================= 100% 由 GDSuperFilter.dll 导出的权威 Schema 动态填充 =================
  // 以下数组绝不硬编码 Grim Dawn 内部枚举 ID；启动后由 C# 推送 set_schema 动态注入。
  let QUALITY_OPTIONS = [['加载中...', '4']];
  let FLAG_OPTIONS = [['加载中...', '0']];
  let SLOT_OPTIONS = [['加载中...', 'item:2']];
  let PLAYER_STAT_OPTIONS = [['加载中...', 'char:21:0']];
  let DAMAGE_TYPE_OPTIONS = [['加载中...', '6:1']];
  let DAMAGE_DOMAIN_OPTIONS = [['加载中...', '9']];
  let RACIAL_TYPE_OPTIONS = [['任意种族 (取最大值)', '0']];
  let RESIST_TYPE_OPTIONS = [['加载中...', '6']];
  let RESIST_DOMAIN_OPTIONS = [['加载中...', '8']];
  let SHIELD_STAT_OPTIONS = [['加载中...', 'shield:0']];
  let CONV_TYPE_OPTIONS = [['加载中...', '2']];
  let PET_STAT_OPTIONS = [['加载中...', 'pcombat:2:60:1']];
  let PET_RESIST_OPTIONS = [['加载中...', '42']];
  let VIS_OPTIONS = [['强制显示', '1'], ['强制隐藏', '2'], ['交由原版过滤', '0']];
  let BEAM_OPTIONS = [['默认光柱', '0']];
  let MINIMAP_OPTIONS = [['默认图标', '0']];
  let SOUND_OPTIONS = [['默认音效', '0']];
  let ELEM_PROP_OPTIONS = [['进攻能力 OA (固定值)', 'oa']];

  const CMP_OPTIONS = [
    ['大于等于 (>=)', 'ge'],
    ['大于 (>)', 'gt'],
    ['等于 (==)', 'eq'],
    ['不等于 (!=)', 'ne'],
    ['小于 (<)', 'lt'],
    ['小于等于 (<=)', 'le'],
  ];

  const AGG_OP_OPTIONS = [
    ['全部满足 (all_of)', 'all'],
    ['任意满足 (any_of)', 'any'],
    ['满足数量 (count_of)', 'count'],
    ['总和 (sum_of)', 'sum'],
    ['最大值 (max_of)', 'max'],
    ['最小值 (min_of)', 'min'],
  ];

  const LEVEL_PROP_OPTIONS = [
    ['物品等级', 'item_level'],
    ['需求等级', 'req_level'],
  ];

  // ================= 快捷数值比较 ↔ 自定义公式属性 双向 1:1 同源注册表 =================
  // 硬约束（由自动化测试门禁死守）：
  // 1. 凡快捷条件本质为「属性 <比较符> 数值」，自定义公式中必有完全同源的取值积木；
  // 2. 凡自定义公式中可选的取值积木，快捷方式中必有完全同源的快捷比较积木；
  // 3. 两侧共用完全相同的下拉枚举数组（全部来自运行库 DLL Schema），绝不允许单边新增导致不一致。
  const NUMERIC_METRIC_SPECS = [
    { id: 'quality',        condType: 'gdsf_cond_quality',        valType: 'gdsf_val_quality',        optionRefs: () => ({ QUALITY: QUALITY_OPTIONS }) },
    { id: 'level',          condType: 'gdsf_cond_level',          valType: 'gdsf_val_level',          optionRefs: () => ({ PROP: LEVEL_PROP_OPTIONS }) },
    { id: 'damage',         condType: 'gdsf_cond_damage',         valType: 'gdsf_val_damage',         optionRefs: () => ({ DTYPE: DAMAGE_TYPE_OPTIONS, DOMAIN: DAMAGE_DOMAIN_OPTIONS }) },
    { id: 'racial_dmg',     condType: 'gdsf_cond_racial_dmg',     valType: 'gdsf_val_racial_dmg',     optionRefs: () => ({ RACE: RACIAL_TYPE_OPTIONS }) },
    { id: 'resist',         condType: 'gdsf_cond_resist',         valType: 'gdsf_val_resist',         optionRefs: () => ({ RTYPE: RESIST_TYPE_OPTIONS, DOMAIN: RESIST_DOMAIN_OPTIONS }) },
    { id: 'tri_res',        condType: 'gdsf_cond_tri_res',        valType: 'gdsf_val_tri_res',        optionRefs: () => ({}) },
    { id: 'player_stat',    condType: 'gdsf_cond_player_stat',    valType: 'gdsf_val_player_stat',    optionRefs: () => ({ STAT: PLAYER_STAT_OPTIONS }) },
    { id: 'shield',         condType: 'gdsf_cond_shield',         valType: 'gdsf_val_shield',         optionRefs: () => ({ STAT: SHIELD_STAT_OPTIONS }) },
    { id: 'conversion',     condType: 'gdsf_cond_conversion',     valType: 'gdsf_val_conversion',     optionRefs: () => ({ FROM: CONV_TYPE_OPTIONS, TO: CONV_TYPE_OPTIONS }) },
    { id: 'all_skills',     condType: 'gdsf_cond_all_skills',     valType: 'gdsf_val_all_skills',     optionRefs: () => ({}) },
    { id: 'mastery_bonus',  condType: 'gdsf_cond_mastery_bonus',  valType: 'gdsf_val_mastery_bonus',  optionRefs: () => ({}) },
    { id: 'skill_bonus',    condType: 'gdsf_cond_skill_bonus',    valType: 'gdsf_val_skill_bonus',    optionRefs: () => ({}) },
    { id: 'pet_stat',       condType: 'gdsf_cond_pet_stat',       valType: 'gdsf_val_pet_stat',       optionRefs: () => ({ STAT: PET_STAT_OPTIONS }) },
    { id: 'pet_resist',     condType: 'gdsf_cond_pet_resist',     valType: 'gdsf_val_pet_resist',     optionRefs: () => ({ RTYPE: PET_RESIST_OPTIONS }) },
    { id: 'pet_conversion', condType: 'gdsf_cond_pet_conversion', valType: 'gdsf_val_pet_conversion', optionRefs: () => ({ FROM: CONV_TYPE_OPTIONS, TO: CONV_TYPE_OPTIONS }) },
  ];

  function toDropdownPairs(enumList, fallback) {
    if (!Array.isArray(enumList) || enumList.length === 0) return fallback;
    return enumList.map((o) => [String(o.labelZh || o.labelEn || o.value), String(o.value)]);
  }

  function propDescToSig(p) {
    if (!p) return null;
    switch (p.binding) {
      case 'item_class': return 'item_class';
      case 'drop_class': return 'drop_class';
      case 'item_type': return 'item_type';
      case 'weapon_type': return 'weapon_type';
      case 'item_level': return 'item_level';
      case 'req_level': return 'req_level';
      case 'has_flag': return `flag:${p.a}`;
      case 'char_stat': return `char:${p.a}:${p.b}`;
      case 'combat_stat': return `combat:${p.a}:${p.b}:${p.c}`;
      case 'skill_stat': return `skill_stat:${p.a}:${p.b}`;
      case 'shield_stat': return `shield:${p.a}`;
      case 'pet_char_stat': return `pet.char:${p.a}:${p.b}`;
      case 'pet_combat_stat': return `pet.combat:${p.a}:${p.b}:${p.c}`;
      case 'conversion': return `conv:${p.a}:${p.b}:${p.c}`;
      case 'all_skills': return 'skills.all';
      case 'racial_dmg': return `racial_dmg:${p.a}`;
      default: return null;
    }
  }

  function astNodeToPropSig(node) {
    if (!node) return null;
    switch (node.kind) {
      case 'item_class': return 'item_class';
      case 'drop_class': return 'drop_class';
      case 'item_type': return 'item_type';
      case 'weapon_type': return 'weapon_type';
      case 'item_level': return 'item_level';
      case 'req_level': return 'req_level';
      case 'has_flag': return `flag:${node.flagId || 0}`;
      case 'char_stat': return `char:${node.attrType || 0}:${node.mode || 0}`;
      case 'combat_stat': return `combat:${node.domain || 0}:${node.combatType || 0}:${node.dmgType || 1}`;
      case 'skill_stat': return `skill_stat:${node.skillType || 0}:${node.isMod || 0}`;
      case 'shield_stat': return `shield:${node.field || 0}`;
      case 'pet_char_stat': return `pet.char:${node.attrType || 0}:${node.mode || 0}`;
      case 'pet_combat_stat': return `pet.combat:${node.domain || 0}:${node.combatType || 0}:${node.dmgType || 1}`;
      case 'conversion': return `conv:${node.scope || 0}:${node.fromType || 0}:${node.toType || 0}`;
      case 'skill_augment': return node.augmentMode === 0 ? 'skills.all' : null;
      case 'prop_hash': return node.strVal && propKeyToRaceId.has(node.strVal) ? `racial_dmg:${propKeyToRaceId.get(node.strVal)}` : null;
      default: return null;
    }
  }

  function propKeyToAst(key, ctxSlot) {
    const p = propDescByKey.get(key);
    let node;
    if (!p) {
      node = { kind: 'prop_hash', strVal: String(key || 'oa') };
    } else {
      switch (p.binding) {
        case 'item_class': node = { kind: 'item_class' }; break;
        case 'drop_class': node = { kind: 'drop_class' }; break;
        case 'item_type': node = { kind: 'item_type' }; break;
        case 'weapon_type': node = { kind: 'weapon_type' }; break;
        case 'item_level': node = { kind: 'item_level' }; break;
        case 'req_level': node = { kind: 'req_level' }; break;
        case 'has_flag': node = { kind: 'has_flag', flagId: p.a }; break;
        case 'char_stat': node = { kind: 'char_stat', attrType: p.a, mode: p.b }; break;
        case 'combat_stat': node = { kind: 'combat_stat', domain: p.a, combatType: p.b, dmgType: p.c }; break;
        case 'skill_stat': node = { kind: 'skill_stat', skillType: p.a, isMod: p.b }; break;
        case 'shield_stat': node = { kind: 'shield_stat', field: p.a }; break;
        case 'pet_char_stat': node = { kind: 'pet_char_stat', attrType: p.a, mode: p.b }; break;
        case 'pet_combat_stat': node = { kind: 'pet_combat_stat', domain: p.a, combatType: p.b, dmgType: p.c }; break;
        case 'conversion': node = { kind: 'conversion', scope: p.a, fromType: p.b, toType: p.c }; break;
        case 'all_skills': node = { kind: 'skill_augment', augmentMode: 0 }; break;
        default: node = { kind: 'prop_hash', strVal: p.key }; break;
      }
    }
    if (ctxSlot === 1) node.ctxSlot = 1;
    return node;
  }

  function applyRuntimeSchema(schema) {
    if (!schema || typeof schema !== 'object') return;
    runtimeSchema = schema;
    const enums = schema.enums || {};
    QUALITY_OPTIONS       = toDropdownPairs(enums.quality, QUALITY_OPTIONS);
    FLAG_OPTIONS          = toDropdownPairs(enums.flag, FLAG_OPTIONS);
    SLOT_OPTIONS          = toDropdownPairs(enums.slot, SLOT_OPTIONS);
    PLAYER_STAT_OPTIONS   = toDropdownPairs(enums.player_stat, PLAYER_STAT_OPTIONS);
    DAMAGE_TYPE_OPTIONS   = toDropdownPairs(enums.damage_type, DAMAGE_TYPE_OPTIONS);
    DAMAGE_DOMAIN_OPTIONS = toDropdownPairs(enums.damage_domain, DAMAGE_DOMAIN_OPTIONS);
    RACIAL_TYPE_OPTIONS   = toDropdownPairs(enums.racial_type, RACIAL_TYPE_OPTIONS);
    RESIST_TYPE_OPTIONS   = toDropdownPairs(enums.resist_type, RESIST_TYPE_OPTIONS);
    RESIST_DOMAIN_OPTIONS = toDropdownPairs(enums.resist_domain, RESIST_DOMAIN_OPTIONS);
    SHIELD_STAT_OPTIONS   = toDropdownPairs(enums.shield_stat, SHIELD_STAT_OPTIONS);
    CONV_TYPE_OPTIONS     = toDropdownPairs(enums.conv_type, CONV_TYPE_OPTIONS);
    PET_STAT_OPTIONS      = toDropdownPairs(enums.pet_stat, PET_STAT_OPTIONS);
    PET_RESIST_OPTIONS    = toDropdownPairs(enums.pet_resist, PET_RESIST_OPTIONS);
    VIS_OPTIONS           = toDropdownPairs(enums.visibility, VIS_OPTIONS);
    BEAM_OPTIONS          = toDropdownPairs(enums.beam, BEAM_OPTIONS);
    MINIMAP_OPTIONS       = toDropdownPairs(enums.minimap, MINIMAP_OPTIONS);
    SOUND_OPTIONS         = toDropdownPairs(enums.sound, SOUND_OPTIONS);

    propDescByKey.clear();
    propKeyBySig.clear();
    raceIdToPropKey.clear();
    propKeyToRaceId.clear();
    const elemOpts = [];
    for (const p of schema.properties || []) {
      if (!p || !p.key) continue;
      propDescByKey.set(p.key, p);
      if (p.binding === 'racial_dmg') {
        raceIdToPropKey.set(String(p.a), p.key);
        propKeyToRaceId.set(p.key, String(p.a));
      }
      const sig = propDescToSig(p);
      if (sig && !propKeyBySig.has(sig)) propKeyBySig.set(sig, p.key);
      if (p.valueType === 'number' && p.group !== 'conversion') {
        elemOpts.push([`${p.labelZh || p.labelEn || p.key} (${p.key})`, p.key]);
      }
    }
    if (elemOpts.length > 0) ELEM_PROP_OPTIONS = elemOpts;

    defineBuiltinBlocks();
    schemaStandardProviders = Array.isArray(schema.standardProviders) ? schema.standardProviders : [];
    rebuildMergedProviderBlocks();
    if (workspace) {
      workspace.updateToolbox(buildToolbox());
    }
  }

  function postToHost(msg) {
    if (window.chrome && window.chrome.webview) {
      window.chrome.webview.postMessage(JSON.stringify(msg));
    }
  }

  // 解析统一属性键 -> ExprNode
  function statKeyToExpr(key) {
    const parts = String(key || '').split(':');
    const prefix = parts[0];
    if (prefix === 'char') {
      return { kind: 'char_stat', attrType: parseInt(parts[1], 10), mode: parseInt(parts[2], 10) };
    }
    if (prefix === 'skill') {
      return { kind: 'skill_stat', skillType: parseInt(parts[1], 10), isMod: parseInt(parts[2], 10) };
    }
    if (prefix === 'combat') {
      return { kind: 'combat_stat', domain: parseInt(parts[1], 10), combatType: parseInt(parts[2], 10), dmgType: parseInt(parts[3], 10) };
    }
    if (prefix === 'shield') {
      return { kind: 'shield_stat', field: parseInt(parts[1], 10) };
    }
    if (prefix === 'pchar') {
      return { kind: 'pet_char_stat', attrType: parseInt(parts[1], 10), mode: parseInt(parts[2], 10) };
    }
    if (prefix === 'pcombat') {
      return { kind: 'pet_combat_stat', domain: parseInt(parts[1], 10), combatType: parseInt(parts[2], 10), dmgType: parseInt(parts[3], 10) };
    }
    return { kind: 'char_stat', attrType: 21, mode: 0 };
  }

  function exprToStatKey(node) {
    if (!node) return null;
    if (node.kind === 'char_stat') return `char:${node.attrType}:${node.mode || 0}`;
    if (node.kind === 'skill_stat') return `skill:${node.skillType}:${node.isMod || 0}`;
    if (node.kind === 'combat_stat') return `combat:${node.domain}:${node.combatType}:${node.dmgType || 1}`;
    if (node.kind === 'shield_stat') return `shield:${node.field}`;
    if (node.kind === 'pet_char_stat') return `pchar:${node.attrType}:${node.mode || 0}`;
    if (node.kind === 'pet_combat_stat') return `pcombat:${node.domain}:${node.combatType}:${node.dmgType || 1}`;
    return null;
  }

  function hasOption(options, val) {
    return options.some((o) => o[1] === val);
  }

  // 自定义可点击选择胶囊字段：支持 prefix / suffix / set / mastery / skill
  class GdsfPickerField extends Blockly.Field {
    constructor(displayText, pickerKind) {
      super(displayText || '点击选择...');
      this.pickerKind_ = pickerKind; // 'affix' | 'set' | 'mastery' | 'skill'
      this.SERIALIZABLE = true;
      this.EDITABLE = true;
    }

    initView() {
      super.initView();
      if (this.borderRect_) {
        this.borderRect_.setAttribute('rx', '4');
        this.borderRect_.setAttribute('ry', '4');
      }
    }

    getText_() {
      const val = this.getValue();
      return val ? `🔍 ${val}` : '🔍 点击选择...';
    }

    showEditor_() {
      const blk = this.getSourceBlock();
      if (!blk) return;
      let kind = this.pickerKind_;
      if (kind === 'affix') {
        const rk = blk.getFieldValue('KIND') || '1';
        kind = rk === '2' ? 'suffix' : 'prefix';
      }
      postToHost({
        type: 'pick_catalog',
        blockId: blk.id,
        kind,
        currentRecords: blk.gdsfRecords_ || [],
        currentLabel: this.getValue() || '',
      });
    }
  }

  function defineBuiltinBlocks() {
    // 1. 两类根入口积木（均不可删除）
    Blockly.Blocks['gdsf_rule_general'] = {
      init: function () {
        this.appendDummyInput().appendField('📋 通用过滤器（顺序短路执行以下规则分支）');
        this.appendStatementInput('BODY').setCheck('GdsfStmt');
        this.setColour(210);
        this.setDeletable(false);
        this.setMovable(true);
      },
    };

    Blockly.Blocks['gdsf_rule_precision'] = {
      init: function () {
        this.appendDummyInput()
          .appendField('🎯 精准底材锁：当装备为【')
          .appendField(new Blockly.FieldLabelSerializable('未指定装备'), 'BASE_NAME')
          .appendField('】时（锁定首条件，不可删除/绕过）');
        this.appendStatementInput('BODY').setCheck('GdsfStmt');
        this.setColour(42);
        this.setDeletable(false);
        this.setMovable(true);
      },
    };

    // 2. if - else if - ... - else 语句积木
    Blockly.Blocks['gdsf_if_mutator_container'] = {
      init: function () {
        this.appendDummyInput().appendField('如果 (if)');
        this.appendStatementInput('STACK');
        this.setColour(200);
        this.contextMenu = false;
      },
    };
    Blockly.Blocks['gdsf_if_mutator_elseif'] = {
      init: function () {
        this.appendDummyInput().appendField('否则如果 (else if)');
        this.setPreviousStatement(true);
        this.setNextStatement(true);
        this.setColour(200);
        this.contextMenu = false;
      },
    };
    Blockly.Blocks['gdsf_if_mutator_else'] = {
      init: function () {
        this.appendDummyInput().appendField('否则 (else)');
        this.setPreviousStatement(true);
        this.setColour(200);
        this.contextMenu = false;
      },
    };

    Blockly.Blocks['gdsf_if'] = {
      init: function () {
        this.elseifCount_ = 0;
        this.elseCount_ = 0;
        this.appendValueInput('IF0').setCheck('Boolean').appendField('如果');
        this.appendStatementInput('DO0').setCheck('GdsfStmt').appendField('则执行');
        this.setPreviousStatement(true, 'GdsfStmt');
        this.setNextStatement(true, 'GdsfStmt');
        this.setColour(200);
        this.setTooltip('点击左上角齿轮或右键可快速增删「否则如果 (else if)」和「否则 (else)」分支，自动强制短路。');
        this.setMutator(new Blockly.icons.MutatorIcon(['gdsf_if_mutator_elseif', 'gdsf_if_mutator_else'], this));
      },
      mutationToDom: function () {
        const c = Blockly.utils.xml.createElement('mutation');
        if (this.elseifCount_) c.setAttribute('elseif', String(this.elseifCount_));
        if (this.elseCount_) c.setAttribute('else', '1');
        return c;
      },
      domToMutation: function (el) {
        this.elseifCount_ = parseInt(el.getAttribute('elseif'), 10) || 0;
        this.elseCount_ = parseInt(el.getAttribute('else'), 10) || 0;
        this.updateShape_();
      },
      saveExtraState: function () {
        return { elseifCount: this.elseifCount_, hasElse: this.elseCount_ > 0 };
      },
      loadExtraState: function (st) {
        this.elseifCount_ = st.elseifCount || 0;
        this.elseCount_ = st.hasElse ? 1 : 0;
        this.updateShape_();
      },
      decompose: function (ws) {
        const container = ws.newBlock('gdsf_if_mutator_container');
        container.initSvg();
        let conn = container.getInput('STACK').connection;
        for (let i = 1; i <= this.elseifCount_; i++) {
          const b = ws.newBlock('gdsf_if_mutator_elseif');
          b.initSvg();
          conn.connect(b.previousConnection);
          conn = b.nextConnection;
        }
        if (this.elseCount_) {
          const b = ws.newBlock('gdsf_if_mutator_else');
          b.initSvg();
          conn.connect(b.previousConnection);
        }
        return container;
      },
      compose: function (container) {
        let clause = container.getInputTargetBlock('STACK');
        const vConns = [null];
        const sConns = [null];
        let elseConn = null;
        let hasElse = false;
        while (clause) {
          if (clause.type === 'gdsf_if_mutator_elseif') {
            vConns.push(clause.valueConnection_);
            sConns.push(clause.statementConnection_);
          } else if (clause.type === 'gdsf_if_mutator_else') {
            hasElse = true;
            elseConn = clause.statementConnection_;
          }
          clause = clause.nextConnection && clause.nextConnection.targetBlock();
        }
        this.elseifCount_ = vConns.length - 1;
        this.elseCount_ = hasElse ? 1 : 0;
        this.updateShape_();
        for (let i = 1; i <= this.elseifCount_; i++) {
          if (vConns[i]) vConns[i].reconnect(this, 'IF' + i);
          if (sConns[i]) sConns[i].reconnect(this, 'DO' + i);
        }
        if (elseConn) elseConn.reconnect(this, 'ELSE');
      },
      saveConnections: function (container) {
        let clause = container.getInputTargetBlock('STACK');
        let i = 1;
        while (clause) {
          if (clause.type === 'gdsf_if_mutator_elseif') {
            const iIf = this.getInput('IF' + i);
            const iDo = this.getInput('DO' + i);
            clause.valueConnection_ = iIf && iIf.connection.targetConnection;
            clause.statementConnection_ = iDo && iDo.connection.targetConnection;
            i++;
          } else if (clause.type === 'gdsf_if_mutator_else') {
            const iEl = this.getInput('ELSE');
            clause.statementConnection_ = iEl && iEl.connection.targetConnection;
          }
          clause = clause.nextConnection && clause.nextConnection.targetBlock();
        }
      },
      updateShape_: function () {
        if (this.getInput('ELSE')) this.removeInput('ELSE');
        let i = 1;
        while (this.getInput('IF' + i)) {
          this.removeInput('IF' + i);
          this.removeInput('DO' + i);
          i++;
        }
        for (let k = 1; k <= this.elseifCount_; k++) {
          this.appendValueInput('IF' + k).setCheck('Boolean').appendField('否则如果');
          this.appendStatementInput('DO' + k).setCheck('GdsfStmt').appendField('则执行');
        }
        if (this.elseCount_) {
          this.appendStatementInput('ELSE').setCheck('GdsfStmt').appendField('否则执行');
        }
      },
      customContextMenu: function (options) {
        const blk = this;
        options.unshift(
          {
            text: '＋ 添加「否则如果 (else if)」分支',
            enabled: true,
            callback: function () { blk.elseifCount_++; blk.updateShape_(); emitRuleChanged(); },
          },
          {
            text: blk.elseCount_ ? '－ 移除「否则 (else)」分支' : '＋ 添加「否则 (else)」分支',
            enabled: true,
            callback: function () { blk.elseCount_ = blk.elseCount_ ? 0 : 1; blk.updateShape_(); emitRuleChanged(); },
          },
          {
            text: '－ 删除最后一个「否则如果」分支',
            enabled: blk.elseifCount_ > 0,
            callback: function () { if (blk.elseifCount_ > 0) { blk.elseifCount_--; blk.updateShape_(); emitRuleChanged(); } },
          }
        );
      },
    };

    // 3. 输出结果积木
    Blockly.Blocks['gdsf_result'] = {
      init: function () {
        this.appendDummyInput()
          .appendField('⚡ 输出结果：')
          .appendField(new Blockly.FieldDropdown(VIS_OPTIONS), 'VIS')
          .appendField(' 光柱:')
          .appendField(new Blockly.FieldDropdown(BEAM_OPTIONS), 'BEAM')
          .appendField(' 小地图:')
          .appendField(new Blockly.FieldDropdown(MINIMAP_OPTIONS), 'MINIMAP')
          .appendField(' 音效:')
          .appendField(new Blockly.FieldDropdown(SOUND_OPTIONS), 'SOUND');
        this.setPreviousStatement(true, 'GdsfStmt');
        this.setNextStatement(false);
        this.setColour(15);
      },
    };

    // 4. 全部快捷条件 + 精简 3 个统一取值块
    Blockly.defineBlocksWithJsonArray([
      // ---- 分类 2: 品质、部位与特征 ----
      {
        type: 'gdsf_cond_quality',
        message0: '装备品质 %1 %2',
        args0: [
          { type: 'field_dropdown', name: 'OP', options: CMP_OPTIONS },
          { type: 'field_dropdown', name: 'QUALITY', options: QUALITY_OPTIONS },
        ],
        output: 'Boolean',
        colour: 150,
      },
      {
        type: 'gdsf_cond_level',
        message0: '%1 %2 %3 级',
        args0: [
          { type: 'field_dropdown', name: 'PROP', options: LEVEL_PROP_OPTIONS },
          { type: 'field_dropdown', name: 'OP', options: CMP_OPTIONS },
          { type: 'field_number', name: 'VAL', value: 94, min: 0, max: 200 },
        ],
        output: 'Boolean',
        colour: 150,
      },
      {
        type: 'gdsf_cond_slot',
        message0: '装备部位/类型 %1 %2',
        args0: [
          { type: 'field_dropdown', name: 'OP', options: [['等于', 'eq'], ['不等于', 'ne']] },
          { type: 'field_dropdown', name: 'SLOT', options: SLOT_OPTIONS },
        ],
        output: 'Boolean',
        colour: 150,
        tooltip: '直接按中文部位或具体武器类型筛选（如项链/戒指/勋章/盾牌/法师副手/双手枪）',
      },
      {
        type: 'gdsf_has_flag',
        message0: '装备特征 %1',
        args0: [{ type: 'field_dropdown', name: 'FLAG', options: FLAG_OPTIONS }],
        output: 'Boolean',
        colour: 150,
      },

      // ---- 分类 3: 角色战斗、生存与技能 ----
      {
        type: 'gdsf_cond_damage',
        message0: '伤害 %1 · %2 %3 %4',
        args0: [
          { type: 'field_dropdown', name: 'DTYPE', options: DAMAGE_TYPE_OPTIONS },
          { type: 'field_dropdown', name: 'DOMAIN', options: DAMAGE_DOMAIN_OPTIONS },
          { type: 'field_dropdown', name: 'OP', options: CMP_OPTIONS },
          { type: 'field_number', name: 'VAL', value: 80 },
        ],
        output: 'Boolean',
        colour: 25,
        tooltip: '支持直伤与持续(DoT)伤害、持续伤时长%、点伤与百分比加成、以及含元素/总伤的等效加成',
      },
      {
        type: 'gdsf_cond_racial_dmg',
        message0: '种族歧视伤害 · 对 %1 %2 %3%',
        args0: [
          { type: 'field_dropdown', name: 'RACE', options: RACIAL_TYPE_OPTIONS },
          { type: 'field_dropdown', name: 'OP', options: CMP_OPTIONS },
          { type: 'field_number', name: 'VAL', value: 15 },
        ],
        output: 'Boolean',
        colour: 25,
        tooltip: '筛选随机词缀或装备上的种族歧视伤害加成%（如对亡灵/虚灵/冥煞/人类/野兽伤害%）',
      },
      {
        type: 'gdsf_cond_resist',
        message0: '抗性 %1 · %2 %3 %4%',
        args0: [
          { type: 'field_dropdown', name: 'RTYPE', options: RESIST_TYPE_OPTIONS },
          { type: 'field_dropdown', name: 'DOMAIN', options: RESIST_DOMAIN_OPTIONS },
          { type: 'field_dropdown', name: 'OP', options: CMP_OPTIONS },
          { type: 'field_number', name: 'VAL', value: 30 },
        ],
        output: 'Boolean',
        colour: 25,
        tooltip: '默认「等效抗性%」自动计入元素抗性与全抗性；也可筛选「抗性上限% (+Max Res)」',
      },
      {
        type: 'gdsf_cond_tri_res',
        message0: '火/冰/电三抗总和(含元素/全抗) %1 %2%',
        args0: [
          { type: 'field_dropdown', name: 'OP', options: CMP_OPTIONS },
          { type: 'field_number', name: 'VAL', value: 90 },
        ],
        output: 'Boolean',
        colour: 25,
      },
      {
        type: 'gdsf_cond_player_stat',
        message0: '角色属性 %1 %2 %3',
        args0: [
          { type: 'field_dropdown', name: 'STAT', options: PLAYER_STAT_OPTIONS },
          { type: 'field_dropdown', name: 'OP', options: CMP_OPTIONS },
          { type: 'field_number', name: 'VAL', value: 80 },
        ],
        output: 'Boolean',
        colour: 35,
        tooltip: '一站式覆盖 OA/DA、生命、攻速/施法/移速/总速、冷却缩减 CDR、ADCTH、护甲与护甲吸收等全部高频角色属性',
      },
      {
        type: 'gdsf_cond_shield',
        message0: '盾牌 %1 %2 %3',
        args0: [
          { type: 'field_dropdown', name: 'STAT', options: SHIELD_STAT_OPTIONS },
          { type: 'field_dropdown', name: 'OP', options: CMP_OPTIONS },
          { type: 'field_number', name: 'VAL', value: 30 },
        ],
        output: 'Boolean',
        colour: 35,
      },
      {
        type: 'gdsf_cond_conversion',
        message0: '伤害转化 %1 → %2 %3 %4%',
        args0: [
          { type: 'field_dropdown', name: 'FROM', options: CONV_TYPE_OPTIONS },
          { type: 'field_dropdown', name: 'TO', options: CONV_TYPE_OPTIONS },
          { type: 'field_dropdown', name: 'OP', options: CMP_OPTIONS },
          { type: 'field_number', name: 'VAL', value: 45 },
        ],
        output: 'Boolean',
        colour: 48,
      },
      {
        type: 'gdsf_cond_all_skills',
        message0: '+全技能等级 %1 %2',
        args0: [
          { type: 'field_dropdown', name: 'OP', options: CMP_OPTIONS },
          { type: 'field_number', name: 'VAL', value: 1, min: 0, max: 10 },
        ],
        output: 'Boolean',
        colour: 265,
      },

      // ---- 分类 4: 宠物加成属性 ----
      {
        type: 'gdsf_cond_pet_stat',
        message0: '🐾 %1 %2 %3',
        args0: [
          { type: 'field_dropdown', name: 'STAT', options: PET_STAT_OPTIONS },
          { type: 'field_dropdown', name: 'OP', options: CMP_OPTIONS },
          { type: 'field_number', name: 'VAL', value: 50 },
        ],
        output: 'Boolean',
        colour: 315,
        tooltip: '直接读取装备上汇总后的真实宠物加成属性（含本体与前后缀）',
      },
      {
        type: 'gdsf_cond_pet_resist',
        message0: '🐾 %1 %2 %3%',
        args0: [
          { type: 'field_dropdown', name: 'RTYPE', options: PET_RESIST_OPTIONS },
          { type: 'field_dropdown', name: 'OP', options: CMP_OPTIONS },
          { type: 'field_number', name: 'VAL', value: 20 },
        ],
        output: 'Boolean',
        colour: 315,
      },
      {
        type: 'gdsf_cond_pet_conversion',
        message0: '🐾 宠物伤害转化 %1 → %2 %3 %4%',
        args0: [
          { type: 'field_dropdown', name: 'FROM', options: CONV_TYPE_OPTIONS },
          { type: 'field_dropdown', name: 'TO', options: CONV_TYPE_OPTIONS },
          { type: 'field_dropdown', name: 'OP', options: CMP_OPTIONS },
          { type: 'field_number', name: 'VAL', value: 25 },
        ],
        output: 'Boolean',
        colour: 315,
      },

      // ---- 分类 5: 逻辑与自定义公式（精简 3 个统一取值块，彻底消灭游离属性） ----
      {
        type: 'gdsf_logic_op',
        message0: '%1 %2 %3',
        args0: [
          { type: 'input_value', name: 'A', check: 'Boolean' },
          { type: 'field_dropdown', name: 'OP', options: [['并且 (AND)', 'and'], ['或者 (OR)', 'or']] },
          { type: 'input_value', name: 'B', check: 'Boolean' },
        ],
        inputsInline: false,
        output: 'Boolean',
        colour: 210,
      },
      {
        type: 'gdsf_logic_not',
        message0: '不满足 (NOT) %1',
        args0: [{ type: 'input_value', name: 'CHILD', check: 'Boolean' }],
        output: 'Boolean',
        colour: 210,
      },
      {
        type: 'gdsf_const_bool',
        message0: '%1',
        args0: [{ type: 'field_dropdown', name: 'VAL', options: [['恒为真 (无条件)', 'true'], ['恒为假', 'false']] }],
        output: 'Boolean',
        colour: 210,
      },
      {
        type: 'gdsf_cmp',
        message0: '数值比较 %1 %2 %3',
        args0: [
          { type: 'input_value', name: 'A', check: 'Number' },
          { type: 'field_dropdown', name: 'OP', options: CMP_OPTIONS },
          { type: 'input_value', name: 'B', check: 'Number' },
        ],
        inputsInline: true,
        output: 'Boolean',
        colour: 195,
        tooltip: '严格数值比较：左右两侧均必须连接数值积木，禁止连接布尔条件',
      },
      {
        type: 'gdsf_math',
        message0: '%1 %2 %3',
        args0: [
          { type: 'input_value', name: 'A', check: 'Number' },
          {
            type: 'field_dropdown',
            name: 'OP',
            options: [
              ['+', 'add'],
              ['-', 'sub'],
              ['×', 'mul'],
              ['÷', 'div'],
              ['取小 (min)', 'min'],
              ['取大 (max)', 'max'],
            ],
          },
          { type: 'input_value', name: 'B', check: 'Number' },
        ],
        inputsInline: true,
        output: 'Number',
        colour: 230,
        tooltip: '四则与极值运算（支持嵌套形成括号优先级；除数为 0 时安全跳过）',
      },
      {
        type: 'gdsf_neg',
        message0: '取负 - %1',
        args0: [{ type: 'input_value', name: 'CHILD', check: 'Number' }],
        inputsInline: true,
        output: 'Number',
        colour: 230,
      },
      {
        type: 'gdsf_number',
        message0: '数值 %1',
        args0: [{ type: 'field_number', name: 'NUM', value: 0 }],
        output: 'Number',
        colour: 230,
      },
      // ---- 15 项自定义公式取值积木（与快捷数值比较积木严格 1:1 双向同源） ----
      {
        type: 'gdsf_val_quality',
        message0: '取装备品质编号 (item.class)',
        output: 'Number',
        colour: 150,
        tooltip: '对应快捷方式「装备品质」：0白/1黄/2绿/3蓝/4紫/16双绿/17特绿双绿（特绿MI请用装备特征）',
      },
      {
        type: 'gdsf_val_level',
        message0: '取 %1',
        args0: [{ type: 'field_dropdown', name: 'PROP', options: LEVEL_PROP_OPTIONS }],
        output: 'Number',
        colour: 150,
        tooltip: '对应快捷方式「物品等级 / 需求等级」',
      },
      {
        type: 'gdsf_val_damage',
        message0: '取伤害值 %1 · %2',
        args0: [
          { type: 'field_dropdown', name: 'DTYPE', options: DAMAGE_TYPE_OPTIONS },
          { type: 'field_dropdown', name: 'DOMAIN', options: DAMAGE_DOMAIN_OPTIONS },
        ],
        output: 'Number',
        colour: 25,
        tooltip: '对应快捷方式「伤害」，用于自定义公式（如火焰伤害 + 闪电伤害）',
      },
      {
        type: 'gdsf_val_racial_dmg',
        message0: '取对 %1 伤害加成%',
        args0: [
          { type: 'field_dropdown', name: 'RACE', options: RACIAL_TYPE_OPTIONS },
        ],
        output: 'Number',
        colour: 25,
        tooltip: '对应快捷方式「种族歧视伤害」，用于自定义公式',
      },
      {
        type: 'gdsf_val_resist',
        message0: '取抗性值 %1 · %2',
        args0: [
          { type: 'field_dropdown', name: 'RTYPE', options: RESIST_TYPE_OPTIONS },
          { type: 'field_dropdown', name: 'DOMAIN', options: RESIST_DOMAIN_OPTIONS },
        ],
        output: 'Number',
        colour: 25,
        tooltip: '对应快捷方式「抗性」，用于自定义公式（如混乱抗 + 虚化抗）',
      },
      {
        type: 'gdsf_val_tri_res',
        message0: '取火/冰/电三抗总和(含元素/全抗)',
        output: 'Number',
        colour: 25,
        tooltip: '对应快捷方式「火/冰/电三抗总和」',
      },
      {
        type: 'gdsf_val_player_stat',
        message0: '取角色属性值 %1',
        args0: [{ type: 'field_dropdown', name: 'STAT', options: PLAYER_STAT_OPTIONS }],
        output: 'Number',
        colour: 35,
        tooltip: '对应快捷方式「角色属性」，用于拼装自定义公式（如 OA - DA）',
      },
      {
        type: 'gdsf_val_shield',
        message0: '取盾牌属性值 %1',
        args0: [{ type: 'field_dropdown', name: 'STAT', options: SHIELD_STAT_OPTIONS }],
        output: 'Number',
        colour: 35,
        tooltip: '对应快捷方式「盾牌属性」',
      },
      {
        type: 'gdsf_val_conversion',
        message0: '取伤害转化% %1 → %2',
        args0: [
          { type: 'field_dropdown', name: 'FROM', options: CONV_TYPE_OPTIONS },
          { type: 'field_dropdown', name: 'TO', options: CONV_TYPE_OPTIONS },
        ],
        output: 'Number',
        colour: 48,
        tooltip: '对应快捷方式「伤害转化」',
      },
      {
        type: 'gdsf_val_all_skills',
        message0: '取 +全技能等级',
        output: 'Number',
        colour: 265,
        tooltip: '对应快捷方式「+全技能等级」',
      },
      {
        type: 'gdsf_val_pet_stat',
        message0: '取🐾 %1',
        args0: [{ type: 'field_dropdown', name: 'STAT', options: PET_STAT_OPTIONS }],
        output: 'Number',
        colour: 315,
        tooltip: '对应快捷方式「🐾 宠物属性」',
      },
      {
        type: 'gdsf_val_pet_resist',
        message0: '取🐾 %1',
        args0: [{ type: 'field_dropdown', name: 'RTYPE', options: PET_RESIST_OPTIONS }],
        output: 'Number',
        colour: 315,
        tooltip: '对应快捷方式「🐾 宠物抗性」',
      },
      {
        type: 'gdsf_val_pet_conversion',
        message0: '取🐾宠物伤害转化% %1 → %2',
        args0: [
          { type: 'field_dropdown', name: 'FROM', options: CONV_TYPE_OPTIONS },
          { type: 'field_dropdown', name: 'TO', options: CONV_TYPE_OPTIONS },
        ],
        output: 'Number',
        colour: 315,
        tooltip: '对应快捷方式「🐾 宠物伤害转化」',
      },
      {
        type: 'gdsf_elem_prop',
        message0: '集合元素 e 的属性 %1',
        args0: [{ type: 'field_dropdown', name: 'PROP', options: ELEM_PROP_OPTIONS }],
        output: 'Number',
        colour: 285,
        tooltip: '在外部集合聚合积木（如 all_of / max_of）内部读取集合元素 e 的属性，可与当前掉落装备做差值比较（如 OA - DA）',
      },
      {
        type: 'gdsf_ext_missing',
        message0: '⚠ 未安装扩展 %1 . %2 (保守跳过)',
        args0: [
          { type: 'field_label_serializable', name: 'PROVIDER', text: 'unknown' },
          { type: 'field_label_serializable', name: 'FN', text: 'fn' },
        ],
        output: 'Number',
        colour: '#666666',
      },
    ]);

    // 高级 .gdsf 表达式只读保真积木（如 let 公式调用、仓库聚合 all_of/count_of、dyn:* 动态键），
    // 确保加载进 Blockly 后绝不被降级篡改为 true
    Blockly.Blocks['gdsf_raw_expr'] = {
      init: function () {
        this.gdsfRawAst_ = null;
        this.appendDummyInput()
          .appendField('🔒 高级表达式:')
          .appendField(new Blockly.FieldLabelSerializable('...'), 'SUMMARY');
        this.setOutput(true, 'Boolean');
        this.setColour('#4D5B75');
        this.setTooltip('该表达式由 .gdsf 高级语法（如 let 公式或集合聚合）导入，原样保真保留，不会被覆盖');
      },
    };

    // 5. 带点击搜索弹窗的胶囊积木（前后缀 / 套装 / 专精加成 / 单技能加成 / 技能修正）
    Blockly.Blocks['gdsf_cond_affix'] = {
      init: function () {
        this.gdsfRecords_ = [];
        this.appendDummyInput()
          .appendField(new Blockly.FieldDropdown([['前缀', '1'], ['后缀', '2']]), 'KIND')
          .appendField('为')
          .appendField(new GdsfPickerField('点击选择词缀...', 'affix'), 'LABEL');
        this.setOutput(true, 'Boolean');
        this.setColour(120);
      },
    };

    Blockly.Blocks['gdsf_cond_set'] = {
      init: function () {
        this.gdsfRecords_ = [];
        this.appendDummyInput()
          .appendField('属于套装')
          .appendField(new GdsfPickerField('点击选择套装...', 'set'), 'LABEL');
        this.setOutput(true, 'Boolean');
        this.setColour(120);
      },
    };

    Blockly.Blocks['gdsf_cond_mastery_bonus'] = {
      init: function () {
        this.gdsfRecords_ = [];
        this.appendDummyInput()
          .appendField('+专精')
          .appendField(new GdsfPickerField('点击选择专精...', 'mastery'), 'LABEL')
          .appendField('等级')
          .appendField(new Blockly.FieldDropdown(CMP_OPTIONS), 'OP')
          .appendField(new Blockly.FieldNumber(1, 0, 10), 'VAL');
        this.setOutput(true, 'Boolean');
        this.setColour(265);
        this.setTooltip('匹配包含「+N 士兵/死灵法师/爆破者等所有技能」的装备');
      },
    };

    Blockly.Blocks['gdsf_cond_skill_bonus'] = {
      init: function () {
        this.gdsfRecords_ = [];
        this.appendDummyInput()
          .appendField('+技能')
          .appendField(new GdsfPickerField('点击选择技能...', 'skill'), 'LABEL')
          .appendField('等级')
          .appendField(new Blockly.FieldDropdown(CMP_OPTIONS), 'OP')
          .appendField(new Blockly.FieldNumber(2, 0, 20), 'VAL');
        this.setOutput(true, 'Boolean');
        this.setColour(265);
        this.setTooltip('匹配包含「+N 指定技能（如节奏打击、刀锋横扫）」的装备');
      },
    };

    Blockly.Blocks['gdsf_cond_skill_mod'] = {
      init: function () {
        this.gdsfRecords_ = [];
        this.appendDummyInput()
          .appendField('含技能修正(词条强化)')
          .appendField(new GdsfPickerField('点击选择技能...', 'skill'), 'LABEL');
        this.setOutput(true, 'Boolean');
        this.setColour(265);
        this.setTooltip('匹配对指定技能拥有专属词条修正（如特绿/紫装改变技能转化、冷却或伤害）的装备');
      },
    };

    Blockly.Blocks['gdsf_val_mastery_bonus'] = {
      init: function () {
        this.gdsfRecords_ = [];
        this.appendDummyInput()
          .appendField('取 +专精')
          .appendField(new GdsfPickerField('点击选择专精...', 'mastery'), 'LABEL')
          .appendField('等级数');
        this.setOutput(true, 'Number');
        this.setColour(265);
        this.setTooltip('对应快捷方式「+专精等级」，用于自定义公式（如 +爆破专精 + +全技能 >= 3）');
      },
    };

    Blockly.Blocks['gdsf_val_skill_bonus'] = {
      init: function () {
        this.gdsfRecords_ = [];
        this.appendDummyInput()
          .appendField('取 +技能')
          .appendField(new GdsfPickerField('点击选择技能...', 'skill'), 'LABEL')
          .appendField('等级数');
        this.setOutput(true, 'Number');
        this.setColour(265);
        this.setTooltip('对应快捷方式「+技能等级」，用于自定义公式（如 +节奏打击 + +全技能 >= 4）');
      },
    };
  }

  function appendProviderArgFields(row, args) {
    (args || []).forEach((arg, idx) => {
      const fieldName = `ARG_${idx}`;
      const label = arg.displayName || arg.name || `arg${idx}`;
      if (Array.isArray(arg.options) && arg.options.length > 0) {
        const opts = arg.options.map((o) => [String(o.label), String(o.value)]);
        row.appendField(` ${label}:`).appendField(new Blockly.FieldDropdown(opts), fieldName);
      } else if (arg.type === 'bool') {
        row.appendField(` ${label}:`).appendField(
          new Blockly.FieldDropdown([['是', 'true'], ['否', 'false']]), fieldName);
      } else if (arg.type === 'string') {
        row.appendField(` ${label}:`).appendField(
          new Blockly.FieldTextInput(arg.default != null ? String(arg.default) : ''), fieldName);
      } else {
        const defNum = arg.default != null ? Number(arg.default) : 0;
        row.appendField(` ${label}:`).appendField(new Blockly.FieldNumber(defNum), fieldName);
      }
    });
  }

  function applyAggOpTypes(blk, op, adjustDefaultVal = false) {
    const isPredBool = (op === 'all' || op === 'any' || op === 'count');
    const isOutBool = (op === 'all' || op === 'any');
    const supportsDefault = (op === 'max' || op === 'min');
    const predInp = blk.getInput('PRED');
    if (predInp && typeof predInp.setCheck === 'function') {
      predInp.setCheck(isPredBool ? 'Boolean' : 'Number');
    }
    const defRow = blk.getInput('DEF_ROW');
    if (defRow && typeof defRow.setVisible === 'function') {
      defRow.setVisible(supportsDefault);
    }
    if (adjustDefaultVal && supportsDefault) {
      const cur = Number(blk.getFieldValue('DEFAULT_VAL'));
      if (op === 'max' && (cur === 999999 || !Number.isFinite(cur))) {
        try { blk.setFieldValue(-999999, 'DEFAULT_VAL'); } catch (_) {}
      } else if (op === 'min' && (cur === -999999 || !Number.isFinite(cur))) {
        try { blk.setFieldValue(999999, 'DEFAULT_VAL'); } catch (_) {}
      }
    }
    blk.setOutput(true, isOutBool ? 'Boolean' : 'Number');
  }

  function rebuildMergedProviderBlocks() {
    const mergedById = new Map();
    for (const p of schemaStandardProviders) {
      if (p && p.providerId) mergedById.set(String(p.providerId).toLowerCase(), p);
    }
    for (const p of extraDynamicProviders) {
      if (p && p.providerId) mergedById.set(String(p.providerId).toLowerCase(), p);
    }
    registeredProviders = Array.from(mergedById.values());
    providerFnMap.clear();

    for (const p of registeredProviders) {
      const readyType = `gdsf_ext_ready__${p.providerId}`;
      Blockly.Blocks[readyType] = {
        init: function () {
          this.appendDummyInput().appendField(`外部扩展 [${p.displayName || p.providerId}] 已就绪`);
          this.setOutput(true, 'Boolean');
          this.setColour(285);
        },
      };

      for (const fn of p.functions || []) {
        const colour = fn.blockly && fn.blockly.colour ? fn.blockly.colour : 285;
        const isCollection = String(fn.returnType || '').toLowerCase() === 'collection';

        if (isCollection) {
          const blockType = `gdsf_ext_agg__${p.providerId}__${fn.name}`;
          providerFnMap.set(`${p.providerId}::${fn.name}`, { provider: p, fn, blockType, isCollection: true });
          Blockly.Blocks[blockType] = {
            init: function () {
              const self = this;
              const opDropdown = new Blockly.FieldDropdown(AGG_OP_OPTIONS, (newOp) => {
                applyAggOpTypes(self, newOp, true);
                return newOp;
              });
              const row = this.appendDummyInput()
                .appendField(`聚合 [${p.displayName || p.providerId}] ${fn.displayName || fn.name}`)
                .appendField(opDropdown, 'AGG_OP');
              appendProviderArgFields(row, fn.args);
              this.appendValueInput('PRED')
                .setCheck('Boolean')
                .appendField('对每件元素 e 计算:');
              const defRow = this.appendDummyInput('DEF_ROW')
                .appendField('仓库为空时使用默认值')
                .appendField(new Blockly.FieldCheckbox('TRUE'), 'USE_DEFAULT')
                .appendField(new Blockly.FieldNumber(-999999), 'DEFAULT_VAL');
              if (typeof defRow.setVisible === 'function') defRow.setVisible(false);
              this.setInputsInline(false);
              this.setOutput(true, 'Boolean');
              this.setColour(colour);
              this.setTooltip((fn.blockly && fn.blockly.tooltip) || fn.description || `${p.providerId}.${fn.name}`);
            },
          };
          continue;
        }

        const blockType = `gdsf_ext__${p.providerId}__${fn.name}`;
        providerFnMap.set(`${p.providerId}::${fn.name}`, { provider: p, fn, blockType, isCollection: false });
        const retCheck = mapTypeToBlocklyCheck(fn.returnType);

        Blockly.Blocks[blockType] = {
          init: function () {
            const row = this.appendDummyInput().appendField(`[${p.displayName || p.providerId}] ${fn.displayName || fn.name}`);
            appendProviderArgFields(row, fn.args);
            this.setOutput(true, retCheck);
            this.setColour(colour);
            this.setTooltip((fn.blockly && fn.blockly.tooltip) || fn.description || `${p.providerId}.${fn.name}`);
          },
        };
      }
    }
  }

  function registerDynamicProviderBlocks(manifests) {
    extraDynamicProviders = Array.isArray(manifests) ? manifests : [];
    rebuildMergedProviderBlocks();
  }

  function mapTypeToBlocklyCheck(t) {
    const s = String(t || 'int32').toLowerCase();
    if (s === 'bool') return 'Boolean';
    if (s === 'string' || s === 'str') return 'String';
    return 'Number';
  }

  function buildToolbox() {
    const contents = [
      {
        kind: 'category',
        name: '🔀 分支与输出结果',
        colour: 200,
        contents: [
          { kind: 'block', type: 'gdsf_if' },
          { kind: 'block', type: 'gdsf_if', extraState: { elseifCount: 0, hasElse: true } },
          { kind: 'block', type: 'gdsf_if', extraState: { elseifCount: 1, hasElse: true } },
          { kind: 'block', type: 'gdsf_result', fields: { VIS: '1', BEAM: '3', MINIMAP: '3', SOUND: '0' } },
          { kind: 'block', type: 'gdsf_result', fields: { VIS: '2', BEAM: '1', MINIMAP: '1', SOUND: '1' } },
        ],
      },
      {
        kind: 'category',
        name: '🏷 品质、部位与词缀',
        colour: 150,
        contents: [
          { kind: 'block', type: 'gdsf_cond_quality', fields: { OP: 'eq', QUALITY: '4' } },
          { kind: 'block', type: 'gdsf_cond_level', fields: { PROP: 'item_level', OP: 'ge', VAL: 94 } },
          { kind: 'block', type: 'gdsf_cond_slot' },
          { kind: 'block', type: 'gdsf_cond_affix' },
          { kind: 'block', type: 'gdsf_cond_set' },
          { kind: 'block', type: 'gdsf_has_flag' },
        ],
      },
      {
        kind: 'category',
        name: '⚔ 角色战斗、生存与技能',
        colour: 25,
        contents: [
          { kind: 'block', type: 'gdsf_cond_damage' },
          { kind: 'block', type: 'gdsf_cond_racial_dmg' },
          { kind: 'block', type: 'gdsf_cond_resist' },
          { kind: 'block', type: 'gdsf_cond_tri_res' },
          { kind: 'block', type: 'gdsf_cond_player_stat' },
          { kind: 'block', type: 'gdsf_cond_shield' },
          { kind: 'block', type: 'gdsf_cond_conversion' },
          { kind: 'block', type: 'gdsf_cond_all_skills' },
          { kind: 'block', type: 'gdsf_cond_mastery_bonus' },
          { kind: 'block', type: 'gdsf_cond_skill_bonus' },
          { kind: 'block', type: 'gdsf_cond_skill_mod' },
        ],
      },
      {
        kind: 'category',
        name: '🐾 宠物加成属性',
        colour: 315,
        contents: [
          { kind: 'block', type: 'gdsf_cond_pet_stat' },
          { kind: 'block', type: 'gdsf_cond_pet_resist' },
          { kind: 'block', type: 'gdsf_cond_pet_conversion' },
          { kind: 'block', type: 'gdsf_has_flag', fields: { FLAG: '5' } },
        ],
      },
      {
        kind: 'category',
        name: '🔗 逻辑与自定义公式',
        colour: 210,
        contents: [
          { kind: 'block', type: 'gdsf_logic_op' },
          { kind: 'block', type: 'gdsf_logic_not' },
          { kind: 'block', type: 'gdsf_cmp' },
          { kind: 'block', type: 'gdsf_math' },
          { kind: 'block', type: 'gdsf_neg' },
          { kind: 'block', type: 'gdsf_number' },
          { kind: 'block', type: 'gdsf_const_bool' },
          // 由 NUMERIC_METRIC_SPECS 自动同源生成全部 14 个数值属性取值块，保证与快捷方式 1:1 双向一致
          ...NUMERIC_METRIC_SPECS.map((s) => ({ kind: 'block', type: s.valType })),
        ],
      },
    ];

    if (registeredProviders.length > 0) {
      const extContents = [];
      let hasCollection = false;
      for (const p of registeredProviders) {
        extContents.push({ kind: 'block', type: `gdsf_ext_ready__${p.providerId}` });
        for (const fn of p.functions || []) {
          const isCol = String(fn.returnType || '').toLowerCase() === 'collection';
          if (isCol) {
            hasCollection = true;
            extContents.push({ kind: 'block', type: `gdsf_ext_agg__${p.providerId}__${fn.name}` });
          } else {
            extContents.push({ kind: 'block', type: `gdsf_ext__${p.providerId}__${fn.name}` });
          }
        }
      }
      if (hasCollection) {
        extContents.push({ kind: 'block', type: 'gdsf_elem_prop' });
      }
      contents.push({
        kind: 'category',
        name: '🔌 外部扩展函数',
        colour: 285,
        contents: extContents,
      });
    }

    return { kind: 'categoryToolbox', contents };
  }

  // ---- Blockly -> StmtNode[] / ExprNode AST ----
  function stmtChainToAst(firstBlock) {
    const list = [];
    let cur = firstBlock;
    while (cur) {
      if (cur.type === 'gdsf_result') {
        list.push({
          kind: 'result',
          stopOnMatch: true,
          action: {
            visibility: parseInt(cur.getFieldValue('VIS') || '1', 10),
            beam: parseInt(cur.getFieldValue('BEAM') || '0', 10),
            minimap: parseInt(cur.getFieldValue('MINIMAP') || '0', 10),
            sound: parseInt(cur.getFieldValue('SOUND') || '0', 10),
            color: 0,
          },
        });
      } else if (cur.type === 'gdsf_if') {
        const branches = [];
        for (let i = 0; i <= cur.elseifCount_; i++) {
          const condBlk = cur.getInputTargetBlock('IF' + i);
          const doBlk = cur.getInputTargetBlock('DO' + i);
          branches.push({
            condition: exprBlockToAst(condBlk) || { kind: 'const_bool', boolVal: true },
            body: stmtChainToAst(doBlk),
          });
        }
        const elseBlk = cur.elseCount_ ? cur.getInputTargetBlock('ELSE') : null;
        list.push({
          kind: 'if_chain',
          branches,
          elseBody: cur.elseCount_ ? stmtChainToAst(elseBlk) : null,
        });
      }
      cur = cur.getNextBlock();
    }
    return list;
  }

  // 共享数值属性 AST 构造器：确保每个快捷数值比较积木与对应公式取值积木产出 100% 一致的左值 AST
  function buildMetricValueAst(metricId, block) {
    switch (metricId) {
      case 'quality':
        return { kind: 'item_class' };
      case 'level':
        return { kind: block.getFieldValue('PROP') || 'item_level' };
      case 'damage': {
        const [ct, dt] = (block.getFieldValue('DTYPE') || '6:1').split(':');
        return {
          kind: 'combat_stat',
          domain: parseInt(block.getFieldValue('DOMAIN') || '9', 10),
          combatType: parseInt(ct, 10),
          dmgType: parseInt(dt, 10),
        };
      }
      case 'racial_dmg': {
        const rid = String(block.getFieldValue('RACE') || '0');
        const key = raceIdToPropKey.get(rid) || 'racial_dmg.any';
        return { kind: 'prop_hash', strVal: key };
      }
      case 'resist':
        return {
          kind: 'combat_stat',
          domain: parseInt(block.getFieldValue('DOMAIN') || '8', 10),
          combatType: parseInt(block.getFieldValue('RTYPE') || '6', 10),
          dmgType: 1,
        };
      case 'tri_res':
        return {
          kind: 'math',
          op: 'add',
          left: {
            kind: 'math',
            op: 'add',
            left: { kind: 'combat_stat', domain: 8, combatType: 6, dmgType: 1 },
            right: { kind: 'combat_stat', domain: 8, combatType: 5, dmgType: 1 },
          },
          right: { kind: 'combat_stat', domain: 8, combatType: 8, dmgType: 1 },
        };
      case 'player_stat':
      case 'shield':
      case 'pet_stat':
        return statKeyToExpr(block.getFieldValue('STAT'));
      case 'conversion':
      case 'pet_conversion':
        return {
          kind: 'conversion',
          scope: metricId === 'pet_conversion' ? 1 : 0,
          fromType: parseInt(block.getFieldValue('FROM') || '2', 10),
          toType: parseInt(block.getFieldValue('TO') || '6', 10),
        };
      case 'all_skills':
        return { kind: 'skill_augment', augmentMode: 0 };
      case 'mastery_bonus':
      case 'skill_bonus':
        return {
          kind: 'skill_augment',
          augmentMode: metricId === 'mastery_bonus' ? 1 : 2,
          records: Array.isArray(block.gdsfRecords_) ? block.gdsfRecords_ : [],
          displayLabel: block.getFieldValue('LABEL') || '',
        };
      case 'pet_resist':
        return {
          kind: 'pet_combat_stat',
          domain: 8,
          combatType: parseInt(block.getFieldValue('RTYPE') || '42', 10),
          dmgType: 1,
        };
      default:
        return { kind: 'const_num', numVal: 0 };
    }
  }

  function exprBlockToAst(block) {
    if (!block) return null;
    const t = block.type;

    if (t === 'gdsf_raw_expr' && block.gdsfRawAst_) {
      return block.gdsfRawAst_;
    }
    if (t === 'gdsf_neg') {
      return { kind: 'neg', child: exprBlockToAst(block.getInputTargetBlock('CHILD')) || { kind: 'const_num', numVal: 0 } };
    }

    // 14 对双向同源数值指标统一处理（cond 与 val 共用 buildMetricValueAst）
    for (const spec of NUMERIC_METRIC_SPECS) {
      if (t === spec.valType) {
        return buildMetricValueAst(spec.id, block);
      }
      if (t === spec.condType) {
        const rhsVal = spec.id === 'quality'
          ? parseInt(block.getFieldValue('QUALITY') || '4', 10)
          : Number(block.getFieldValue('VAL')) || 0;
        return {
          kind: 'cmp',
          op: block.getFieldValue('OP') || (spec.id === 'quality' ? 'eq' : 'ge'),
          left: buildMetricValueAst(spec.id, block),
          right: { kind: 'const_num', numVal: Number.isFinite(rhsVal) ? rhsVal : 0 },
        };
      }
    }

    if (t === 'gdsf_cond_slot') {
      const [k, v] = (block.getFieldValue('SLOT') || 'item:2').split(':');
      return {
        kind: 'cmp',
        op: block.getFieldValue('OP') || 'eq',
        left: { kind: k === 'wpn' ? 'weapon_type' : 'item_type' },
        right: { kind: 'const_num', numVal: parseInt(v, 10) },
      };
    }
    if (t === 'gdsf_cond_affix') {
      return {
        kind: 'record_in',
        recordKind: parseInt(block.getFieldValue('KIND') || '1', 10),
        records: Array.isArray(block.gdsfRecords_) ? block.gdsfRecords_ : [],
        displayLabel: block.getFieldValue('LABEL') || '',
      };
    }
    if (t === 'gdsf_cond_set') {
      return {
        kind: 'record_in',
        recordKind: 3,
        records: Array.isArray(block.gdsfRecords_) ? block.gdsfRecords_ : [],
        displayLabel: block.getFieldValue('LABEL') || '',
      };
    }
    if (t === 'gdsf_cond_skill_mod') {
      return {
        kind: 'skill_augment',
        augmentMode: 3,
        records: Array.isArray(block.gdsfRecords_) ? block.gdsfRecords_ : [],
        displayLabel: block.getFieldValue('LABEL') || '',
      };
    }
    if (t === 'gdsf_has_flag') {
      return { kind: 'has_flag', flagId: parseInt(block.getFieldValue('FLAG') || '0', 10) };
    }
    if (t === 'gdsf_logic_op') {
      const op = block.getFieldValue('OP') || 'and';
      const children = [];
      const a = exprBlockToAst(block.getInputTargetBlock('A'));
      const b = exprBlockToAst(block.getInputTargetBlock('B'));
      if (a) children.push(a);
      if (b) children.push(b);
      return { kind: op, children };
    }
    if (t === 'gdsf_logic_not') {
      return { kind: 'not', child: exprBlockToAst(block.getInputTargetBlock('CHILD')) || { kind: 'const_bool', boolVal: false } };
    }
    if (t === 'gdsf_const_bool') {
      return { kind: 'const_bool', boolVal: block.getFieldValue('VAL') === 'true' };
    }
    if (t === 'gdsf_cmp') {
      return {
        kind: 'cmp',
        op: block.getFieldValue('OP') || 'eq',
        left: exprBlockToAst(block.getInputTargetBlock('A')) || { kind: 'const_num', numVal: 0 },
        right: exprBlockToAst(block.getInputTargetBlock('B')) || { kind: 'const_num', numVal: 0 },
      };
    }
    if (t === 'gdsf_math') {
      return {
        kind: 'math',
        op: block.getFieldValue('OP') || 'add',
        left: exprBlockToAst(block.getInputTargetBlock('A')) || { kind: 'const_num', numVal: 0 },
        right: exprBlockToAst(block.getInputTargetBlock('B')) || { kind: 'const_num', numVal: 0 },
      };
    }
    if (t === 'gdsf_number') {
      const n = Number(block.getFieldValue('NUM'));
      return { kind: 'const_num', numVal: Number.isFinite(n) ? n : 0 };
    }
    if (t === 'gdsf_elem_prop') {
      return propKeyToAst(block.getFieldValue('PROP') || 'oa', 1);
    }
    if (t.startsWith('gdsf_ext_ready__')) {
      return { kind: 'ext_ready', providerId: t.substring('gdsf_ext_ready__'.length) };
    }
    if (t.startsWith('gdsf_ext_agg__')) {
      const parts = t.substring('gdsf_ext_agg__'.length).split('__');
      const pid = parts[0];
      const fnName = parts.slice(1).join('__');
      const meta = providerFnMap.get(`${pid}::${fnName}`);
      const args = [];
      const argTypes = [];
      if (meta && meta.fn && meta.fn.args) {
        meta.fn.args.forEach((arg, idx) => {
          const val = block.getFieldValue(`ARG_${idx}`);
          argTypes.push(arg.type || 'int32');
          if (arg.type === 'bool') args.push({ kind: 'const_bool', boolVal: val === 'true' });
          else if (arg.type === 'string') args.push({ kind: 'const_str', strVal: String(val || '') });
          else if (arg.type === 'float32' || arg.type === 'float' || arg.type === 'number') args.push({ kind: 'const_num', numVal: Number(val) || 0 });
          else args.push({ kind: 'const_int', intVal: parseInt(val, 10) || 0 });
        });
      }
      const aggOp = block.getFieldValue('AGG_OP') || 'all';
      const isBoolPred = (aggOp === 'all' || aggOp === 'any' || aggOp === 'count');
      const ast = {
        kind: 'agg_ext',
        op: aggOp,
        providerId: pid,
        fnName,
        argTypes,
        args,
        lambdaParam: 'e',
        lambdaBody: exprBlockToAst(block.getInputTargetBlock('PRED')) ||
          (isBoolPred ? { kind: 'const_bool', boolVal: true } : { kind: 'const_num', numVal: 0 }),
      };
      if ((aggOp === 'max' || aggOp === 'min') && block.getFieldValue('USE_DEFAULT') === 'TRUE') {
        const dv = Number(block.getFieldValue('DEFAULT_VAL'));
        ast.right = { kind: 'const_num', numVal: Number.isFinite(dv) ? dv : 0 };
      }
      return ast;
    }
    if (t.startsWith('gdsf_ext__')) {
      const parts = t.substring('gdsf_ext__'.length).split('__');
      const pid = parts[0];
      const fnName = parts.slice(1).join('__');
      const meta = providerFnMap.get(`${pid}::${fnName}`);
      const args = [];
      const argTypes = [];
      if (meta && meta.fn && meta.fn.args) {
        meta.fn.args.forEach((arg, idx) => {
          const val = block.getFieldValue(`ARG_${idx}`);
          argTypes.push(arg.type || 'int32');
          if (arg.type === 'bool') args.push({ kind: 'const_bool', boolVal: val === 'true' });
          else if (arg.type === 'string') args.push({ kind: 'const_str', strVal: String(val || '') });
          else if (arg.type === 'float32' || arg.type === 'float') args.push({ kind: 'const_float', floatVal: Number(val) || 0 });
          else args.push({ kind: 'const_int', intVal: parseInt(val, 10) || 0 });
        });
      }
      return {
        kind: 'ext_call',
        providerId: pid,
        fnName,
        returnType: meta && meta.fn ? meta.fn.returnType : 'int32',
        argTypes,
        args,
      };
    }
    if (t === 'gdsf_ext_missing') {
      return {
        kind: 'ext_call',
        providerId: block.getFieldValue('PROVIDER') || 'unknown',
        fnName: block.getFieldValue('FN') || 'fn',
        returnType: 'int32',
        args: [],
      };
    }
    return { kind: 'const_bool', boolVal: true };
  }

  // ---- AST -> Blockly Blocks（全部折叠还原为最直观的一拖即用积木） ----
  function mkBlock(type) {
    const b = workspace.newBlock(type);
    b.initSvg();
    return b;
  }

  function connectValue(parent, inputName, child) {
    if (!parent || !child) return;
    const inp = parent.getInput(inputName);
    if (inp && inp.connection && child.outputConnection) {
      inp.connection.connect(child.outputConnection);
    }
  }

  function connectStmtList(parent, inputName, stmts) {
    if (!parent || !Array.isArray(stmts) || stmts.length === 0) return;
    const inp = parent.getInput(inputName);
    if (!inp || !inp.connection) return;
    let prevConn = inp.connection;
    for (const s of stmts) {
      const blk = stmtAstToBlock(s);
      if (!blk) continue;
      if (blk.previousConnection && prevConn) prevConn.connect(blk.previousConnection);
      prevConn = blk.nextConnection;
    }
  }

  function stmtAstToBlock(stmt) {
    if (!stmt) return null;
    if (stmt.kind === 'result') {
      const b = mkBlock('gdsf_result');
      const act = stmt.action || {};
      b.setFieldValue(String(act.visibility ?? 1), 'VIS');
      b.setFieldValue(String(act.beam ?? 0), 'BEAM');
      b.setFieldValue(String(act.minimap ?? 0), 'MINIMAP');
      b.setFieldValue(String(act.sound ?? 0), 'SOUND');
      return b;
    }
    if (stmt.kind === 'if_chain') {
      const branches = Array.isArray(stmt.branches) ? stmt.branches : [];
      const hasElse = Array.isArray(stmt.elseBody) && stmt.elseBody.length > 0;
      const b = mkBlock('gdsf_if');
      b.elseifCount_ = Math.max(0, branches.length - 1);
      b.elseCount_ = hasElse ? 1 : 0;
      b.updateShape_();
      branches.forEach((br, idx) => {
        connectValue(b, 'IF' + idx, exprAstToBlock(br.condition));
        connectStmtList(b, 'DO' + idx, br.body);
      });
      if (hasElse) connectStmtList(b, 'ELSE', stmt.elseBody);
      return b;
    }
    return null;
  }

  function isTriResExpr(node) {
    if (!node || node.kind !== 'math' || node.op !== 'add') return false;
    const l = node.left;
    const r = node.right;
    const isRes = (n, ct) => n && n.kind === 'combat_stat' && (n.domain === 3 || n.domain === 8) && n.combatType === ct;
    return l && l.kind === 'math' && l.op === 'add' && isRes(l.left, 6) && isRes(l.right, 5) && isRes(r, 8);
  }

  function extractNumVal(node) {
    if (!node) return null;
    if (node.kind === 'const_num') return Number(node.numVal ?? 0);
    if (node.kind === 'const_int') return Number(node.intVal ?? 0);
    if (node.kind === 'const_float') return Number(node.floatVal ?? 0);
    return null;
  }

  function inferAstBlocklyCheck(node) {
    if (!node) return 'Boolean';
    switch (node.kind) {
      case 'const_bool':
      case 'has_flag':
      case 'record_in':
      case 'cmp':
      case 'and':
      case 'or':
      case 'not':
      case 'ext_ready':
        return 'Boolean';
      case 'agg_ext':
        return (node.op === 'all' || node.op === 'any') ? 'Boolean' : 'Number';
      case 'skill_augment':
        return node.augmentMode === 3 ? 'Boolean' : 'Number';
      case 'const_str':
        return 'String';
      default:
        return 'Number';
    }
  }

  function exprAstToBlock(node) {
    if (!node) return null;

    // 集合元素 e 上下文属性（ctxSlot === 1）直接还原为可编辑的「集合元素 e 的属性」积木
    if (node.ctxSlot === 1) {
      const sig = astNodeToPropSig(node);
      const key = (sig && propKeyBySig.get(sig)) || (node.kind === 'prop_hash' ? node.strVal : null);
      if (key && hasOption(ELEM_PROP_OPTIONS, key)) {
        const b = mkBlock('gdsf_elem_prop');
        b.setFieldValue(key, 'PROP');
        return b;
      }
    }

    if (node.kind === 'cmp' && node.left && node.right) {
      const op = node.op || 'ge';
      const numVal = extractNumVal(node.right);

      if (node.left.kind === 'item_class' && numVal !== null && hasOption(QUALITY_OPTIONS, String(Math.round(numVal)))) {
        const b = mkBlock('gdsf_cond_quality');
        b.setFieldValue(op, 'OP');
        b.setFieldValue(String(Math.round(numVal)), 'QUALITY');
        return b;
      }
      if ((node.left.kind === 'item_level' || node.left.kind === 'req_level') && numVal !== null) {
        const b = mkBlock('gdsf_cond_level');
        b.setFieldValue(node.left.kind, 'PROP');
        b.setFieldValue(op, 'OP');
        b.setFieldValue(String(numVal), 'VAL');
        return b;
      }
      if ((node.left.kind === 'item_type' || node.left.kind === 'weapon_type') && numVal !== null) {
        const sk = `${node.left.kind === 'weapon_type' ? 'wpn' : 'item'}:${Math.round(numVal)}`;
        if (hasOption(SLOT_OPTIONS, sk)) {
          const b = mkBlock('gdsf_cond_slot');
          b.setFieldValue(op === 'ne' ? 'ne' : 'eq', 'OP');
          b.setFieldValue(sk, 'SLOT');
          return b;
        }
      }
      if (isTriResExpr(node.left) && numVal !== null) {
        const b = mkBlock('gdsf_cond_tri_res');
        b.setFieldValue(op, 'OP');
        b.setFieldValue(String(numVal), 'VAL');
        return b;
      }
      if (node.left.kind === 'conversion' && numVal !== null) {
        const b = mkBlock(node.left.scope === 1 ? 'gdsf_cond_pet_conversion' : 'gdsf_cond_conversion');
        b.setFieldValue(String(node.left.fromType || 2), 'FROM');
        b.setFieldValue(String(node.left.toType || 6), 'TO');
        b.setFieldValue(op, 'OP');
        b.setFieldValue(String(numVal), 'VAL');
        return b;
      }
      if (node.left.kind === 'skill_augment' && numVal !== null) {
        if (node.left.augmentMode === 0) {
          const b = mkBlock('gdsf_cond_all_skills');
          b.setFieldValue(op, 'OP');
          b.setFieldValue(String(numVal), 'VAL');
          return b;
        }
        if (node.left.augmentMode === 1 || node.left.augmentMode === 2) {
          const b = mkBlock(node.left.augmentMode === 1 ? 'gdsf_cond_mastery_bonus' : 'gdsf_cond_skill_bonus');
          b.gdsfRecords_ = Array.isArray(node.left.records) ? node.left.records : [];
          b.setFieldValue(node.left.displayLabel || '点击选择...', 'LABEL');
          b.setFieldValue(op, 'OP');
          b.setFieldValue(String(numVal), 'VAL');
          return b;
        }
      }

      if (node.left.kind === 'prop_hash' && numVal !== null && node.left.strVal && propKeyToRaceId.has(node.left.strVal)) {
        const b = mkBlock('gdsf_cond_racial_dmg');
        b.setFieldValue(propKeyToRaceId.get(node.left.strVal), 'RACE');
        b.setFieldValue(op, 'OP');
        b.setFieldValue(String(numVal), 'VAL');
        return b;
      }
      if (numVal !== null) {
        const sk = exprToStatKey(node.left);
        if (sk && hasOption(PLAYER_STAT_OPTIONS, sk)) {
          const b = mkBlock('gdsf_cond_player_stat');
          b.setFieldValue(sk, 'STAT');
          b.setFieldValue(op, 'OP');
          b.setFieldValue(String(numVal), 'VAL');
          return b;
        }
        if (sk && hasOption(SHIELD_STAT_OPTIONS, sk)) {
          const b = mkBlock('gdsf_cond_shield');
          b.setFieldValue(sk, 'STAT');
          b.setFieldValue(op, 'OP');
          b.setFieldValue(String(numVal), 'VAL');
          return b;
        }
        if (sk && hasOption(PET_STAT_OPTIONS, sk)) {
          const b = mkBlock('gdsf_cond_pet_stat');
          b.setFieldValue(sk, 'STAT');
          b.setFieldValue(op, 'OP');
          b.setFieldValue(String(numVal), 'VAL');
          return b;
        }
        if (node.left.kind === 'pet_combat_stat' && (node.left.domain === 3 || node.left.domain === 8)) {
          const rt = String(node.left.combatType);
          if (hasOption(PET_RESIST_OPTIONS, rt)) {
            const b = mkBlock('gdsf_cond_pet_resist');
            b.setFieldValue(rt, 'RTYPE');
            b.setFieldValue(op, 'OP');
            b.setFieldValue(String(numVal), 'VAL');
            return b;
          }
        }
        if (node.left.kind === 'combat_stat') {
          const dom = node.left.domain;
          if (dom === 3 || dom === 7 || dom === 8 || dom === 10 || dom === 12) {
            const rt = String(node.left.combatType);
            if (hasOption(RESIST_TYPE_OPTIONS, rt)) {
              const b = mkBlock('gdsf_cond_resist');
              b.setFieldValue(rt, 'RTYPE');
              b.setFieldValue(String(dom), 'DOMAIN');
              b.setFieldValue(op, 'OP');
              b.setFieldValue(String(numVal), 'VAL');
              return b;
            }
          }
          const dtKey = `${node.left.combatType}:${node.left.dmgType || 1}`;
          if (hasOption(DAMAGE_TYPE_OPTIONS, dtKey) && hasOption(DAMAGE_DOMAIN_OPTIONS, String(dom))) {
            const b = mkBlock('gdsf_cond_damage');
            b.setFieldValue(dtKey, 'DTYPE');
            b.setFieldValue(String(dom), 'DOMAIN');
            b.setFieldValue(op, 'OP');
            b.setFieldValue(String(numVal), 'VAL');
            return b;
          }
        }
      }
    }

    switch (node.kind) {
      case 'const_bool': {
        const b = mkBlock('gdsf_const_bool');
        b.setFieldValue(node.boolVal ? 'true' : 'false', 'VAL');
        return b;
      }
      case 'const_num': {
        const b = mkBlock('gdsf_number');
        b.setFieldValue(String(node.numVal ?? 0), 'NUM');
        return b;
      }
      case 'const_int': {
        const b = mkBlock('gdsf_number');
        b.setFieldValue(String(node.intVal || 0), 'NUM');
        return b;
      }
      case 'const_float': {
        const b = mkBlock('gdsf_number');
        b.setFieldValue(String(node.floatVal || 0), 'NUM');
        return b;
      }
      case 'item_class':
        return mkBlock('gdsf_val_quality');
      case 'item_level':
      case 'req_level': {
        const b = mkBlock('gdsf_val_level');
        b.setFieldValue(node.kind, 'PROP');
        return b;
      }
      case 'neg': {
        const b = mkBlock('gdsf_neg');
        connectValue(b, 'CHILD', exprAstToBlock(node.child || node.left));
        return b;
      }
      case 'has_flag': {
        const b = mkBlock('gdsf_has_flag');
        b.setFieldValue(String(node.flagId || 0), 'FLAG');
        return b;
      }
      case 'record_in': {
        const rk = node.recordKind || 1;
        if (rk === 3) {
          const b = mkBlock('gdsf_cond_set');
          b.gdsfRecords_ = Array.isArray(node.records) ? node.records : [];
          b.setFieldValue(node.displayLabel || '点击选择套装...', 'LABEL');
          return b;
        }
        const b = mkBlock('gdsf_cond_affix');
        b.gdsfRecords_ = Array.isArray(node.records) ? node.records : [];
        b.setFieldValue(rk === 2 ? '2' : '1', 'KIND');
        b.setFieldValue(node.displayLabel || '点击选择词缀...', 'LABEL');
        return b;
      }
      case 'conversion': {
        const b = mkBlock(node.scope === 1 ? 'gdsf_val_pet_conversion' : 'gdsf_val_conversion');
        b.setFieldValue(String(node.fromType || 2), 'FROM');
        b.setFieldValue(String(node.toType || 6), 'TO');
        return b;
      }
      case 'skill_augment': {
        if (node.augmentMode === 0) {
          return mkBlock('gdsf_val_all_skills');
        }
        if (node.augmentMode === 1 || node.augmentMode === 2) {
          const b = mkBlock(node.augmentMode === 1 ? 'gdsf_val_mastery_bonus' : 'gdsf_val_skill_bonus');
          b.gdsfRecords_ = Array.isArray(node.records) ? node.records : [];
          b.setFieldValue(node.displayLabel || (node.augmentMode === 1 ? '点击选择专精...' : '点击选择技能...'), 'LABEL');
          return b;
        }
        const b = mkBlock('gdsf_cond_skill_mod');
        b.gdsfRecords_ = Array.isArray(node.records) ? node.records : [];
        b.setFieldValue(node.displayLabel || '点击选择技能...', 'LABEL');
        return b;
      }
      case 'char_stat':
      case 'skill_stat':
      case 'combat_stat':
      case 'shield_stat': {
        const sk = exprToStatKey(node);
        if (node.kind === 'combat_stat' && (node.domain === 3 || node.domain === 7 || node.domain === 8 || node.domain === 10 || node.domain === 12)) {
          const rt = String(node.combatType);
          if (hasOption(RESIST_TYPE_OPTIONS, rt)) {
            const b = mkBlock('gdsf_val_resist');
            b.setFieldValue(rt, 'RTYPE');
            b.setFieldValue(String(node.domain), 'DOMAIN');
            return b;
          }
        }
        if (sk && hasOption(PLAYER_STAT_OPTIONS, sk)) {
          const b = mkBlock('gdsf_val_player_stat');
          b.setFieldValue(sk, 'STAT');
          return b;
        }
        if (sk && hasOption(SHIELD_STAT_OPTIONS, sk)) {
          const b = mkBlock('gdsf_val_shield');
          b.setFieldValue(sk, 'STAT');
          return b;
        }
        if (node.kind === 'combat_stat') {
          const dtKey = `${node.combatType}:${node.dmgType || 1}`;
          if (hasOption(DAMAGE_TYPE_OPTIONS, dtKey) && hasOption(DAMAGE_DOMAIN_OPTIONS, String(node.domain))) {
            const b = mkBlock('gdsf_val_damage');
            b.setFieldValue(dtKey, 'DTYPE');
            b.setFieldValue(String(node.domain), 'DOMAIN');
            return b;
          }
        }
        const b = mkBlock('gdsf_val_player_stat');
        if (sk && hasOption(PLAYER_STAT_OPTIONS, sk)) b.setFieldValue(sk, 'STAT');
        return b;
      }
      case 'pet_char_stat':
      case 'pet_combat_stat': {
        if (node.kind === 'pet_combat_stat' && (node.domain === 3 || node.domain === 8)) {
          const rt = String(node.combatType);
          if (hasOption(PET_RESIST_OPTIONS, rt)) {
            const b = mkBlock('gdsf_val_pet_resist');
            b.setFieldValue(rt, 'RTYPE');
            return b;
          }
        }
        const sk = exprToStatKey(node);
        const b = mkBlock('gdsf_val_pet_stat');
        if (sk && hasOption(PET_STAT_OPTIONS, sk)) b.setFieldValue(sk, 'STAT');
        return b;
      }
      case 'not': {
        const b = mkBlock('gdsf_logic_not');
        connectValue(b, 'CHILD', exprAstToBlock(node.child || node.left));
        return b;
      }
      case 'and':
      case 'or': {
        const list = (node.children && node.children.length > 0)
          ? node.children : [node.left, node.right].filter(Boolean);
        if (list.length === 0) return exprAstToBlock({ kind: 'const_bool', boolVal: true });
        let acc = exprAstToBlock(list[0]);
        for (let i = 1; i < list.length; i++) {
          const opBlock = mkBlock('gdsf_logic_op');
          opBlock.setFieldValue(node.kind, 'OP');
          connectValue(opBlock, 'A', acc);
          connectValue(opBlock, 'B', exprAstToBlock(list[i]));
          acc = opBlock;
        }
        return acc;
      }
      case 'cmp': {
        const b = mkBlock('gdsf_cmp');
        b.setFieldValue(node.op || 'eq', 'OP');
        connectValue(b, 'A', exprAstToBlock(node.left));
        connectValue(b, 'B', exprAstToBlock(node.right));
        return b;
      }
      case 'math': {
        if (isTriResExpr(node)) {
          return mkBlock('gdsf_val_tri_res');
        }
        const b = mkBlock('gdsf_math');
        b.setFieldValue(node.op || 'add', 'OP');
        connectValue(b, 'A', exprAstToBlock(node.left));
        connectValue(b, 'B', exprAstToBlock(node.right));
        return b;
      }
      case 'ext_ready': {
        const bt = `gdsf_ext_ready__${node.providerId}`;
        if (Blockly.Blocks[bt]) return mkBlock(bt);
        const fb = mkBlock('gdsf_ext_missing');
        fb.setFieldValue(node.providerId || 'unknown', 'PROVIDER');
        fb.setFieldValue('__ready__', 'FN');
        return fb;
      }
      case 'agg_ext': {
        const bt = `gdsf_ext_agg__${node.providerId}__${node.fnName}`;
        if (Blockly.Blocks[bt]) {
          const b = mkBlock(bt);
          const aggOp = node.op || 'all';
          try { b.setFieldValue(aggOp, 'AGG_OP'); } catch (_) {}
          applyAggOpTypes(b, aggOp, false);
          if (aggOp === 'max' || aggOp === 'min') {
            const defNum = extractNumVal(node.right);
            if (defNum !== null) {
              try {
                b.setFieldValue('TRUE', 'USE_DEFAULT');
                b.setFieldValue(defNum, 'DEFAULT_VAL');
              } catch (_) {}
            } else {
              try { b.setFieldValue('FALSE', 'USE_DEFAULT'); } catch (_) {}
            }
          }
          (node.args || []).forEach((arg, idx) => {
            const val = arg.kind === 'const_bool' ? String(!!arg.boolVal)
              : arg.kind === 'const_str' ? (arg.strVal || '')
              : arg.kind === 'const_num' ? String(arg.numVal ?? 0)
              : arg.kind === 'const_float' ? String(arg.floatVal || 0)
              : String(arg.intVal || 0);
            try { b.setFieldValue(val, `ARG_${idx}`); } catch (_) {}
          });
          connectValue(b, 'PRED', exprAstToBlock(node.lambdaBody));
          return b;
        }
        const raw = mkBlock('gdsf_raw_expr');
        raw.gdsfRawAst_ = node;
        raw.setOutput(true, inferAstBlocklyCheck(node));
        raw.setFieldValue(`${node.op || 'all'}_of(ext.${node.providerId}.${node.fnName}, ...)`, 'SUMMARY');
        return raw;
      }
      case 'prop_hash': {
        if (node.strVal && propKeyToRaceId.has(node.strVal)) {
          const b = mkBlock('gdsf_val_racial_dmg');
          b.setFieldValue(propKeyToRaceId.get(node.strVal), 'RACE');
          return b;
        }
        const raw = mkBlock('gdsf_raw_expr');
        raw.gdsfRawAst_ = node;
        raw.setOutput(true, inferAstBlocklyCheck(node));
        raw.setFieldValue(`item["dyn:${node.strVal || ''}"]`, 'SUMMARY');
        return raw;
      }
      case 'ext_call': {
        const bt = `gdsf_ext__${node.providerId}__${node.fnName}`;
        if (Blockly.Blocks[bt]) {
          const b = mkBlock(bt);
          (node.args || []).forEach((arg, idx) => {
            const val = arg.kind === 'const_bool' ? String(!!arg.boolVal)
              : arg.kind === 'const_str' ? (arg.strVal || '')
              : arg.kind === 'const_float' ? String(arg.floatVal || 0)
              : String(arg.intVal || 0);
            try { b.setFieldValue(val, `ARG_${idx}`); } catch (_) {}
          });
          return b;
        }
        const fb = mkBlock('gdsf_ext_missing');
        fb.setFieldValue(node.providerId || 'unknown', 'PROVIDER');
        fb.setFieldValue(node.fnName || 'fn', 'FN');
        fb.setOutput(true, mapTypeToBlocklyCheck(node.returnType || 'number'));
        return fb;
      }
      default: {
        // 绝不静默篡改为 true：使用只读保真积木完整保留未知/高级 AST 节点
        const raw = mkBlock('gdsf_raw_expr');
        raw.gdsfRawAst_ = node;
        raw.setOutput(true, inferAstBlocklyCheck(node));
        const label = node.kind === 'agg_ext'
          ? `${node.op || 'all'}_of(ext.${node.providerId}.${node.fnName}, ...)`
          : node.kind === 'formula_call'
            ? `${node.fnName}(...)`
            : node.kind === 'prop_hash'
              ? `item["dyn:${node.strVal || ''}"]`
              : `${node.kind || 'expr'}`;
        raw.setFieldValue(label, 'SUMMARY');
        return raw;
      }
    }
  }

  function validateWorkspace() {
    if (!workspace) return { errors: [], warnings: [] };
    const errors = [];
    const warnings = [];
    const allBlocks = workspace.getAllBlocks(false);
    for (const blk of allBlocks) {
      blk.setWarningText(null);
    }

    const pRoots = workspace.getBlocksByType('gdsf_rule_precision', false);
    const gRoots = workspace.getBlocksByType('gdsf_rule_general', false);
    const root = (pRoots && pRoots.length > 0) ? pRoots[0] : (gRoots && gRoots.length > 0 ? gRoots[0] : null);
    const connectedIds = new Set();
    if (root) {
      for (const d of root.getDescendants(false)) connectedIds.add(d.id);
    }

    for (const blk of allBlocks) {
      if (root && !connectedIds.has(blk.id)) {
        blk.setWarningText('此积木未连接到规则主干内，不会被编译生效');
        warnings.push(`存在未连接的游离积木（${blk.type}）`);
        continue;
      }

      const t = blk.type;
      if (t === 'gdsf_if') {
        for (let i = 0; i <= (blk.elseifCount_ || 0); i++) {
          if (!blk.getInputTargetBlock('IF' + i)) {
            const msg = `第 ${i + 1} 个条件分支缺少布尔条件积木`;
            blk.setWarningText(msg);
            errors.push(msg);
          }
          if (!blk.getInputTargetBlock('DO' + i)) {
            const msg = `第 ${i + 1} 个条件分支缺少「输出结果」动作`;
            if (!blk.getWarningText()) blk.setWarningText(msg);
            warnings.push(msg);
          }
        }
        if (blk.elseCount_ && !blk.getInputTargetBlock('ELSE')) {
          const msg = 'else 分支缺少「输出结果」动作';
          if (!blk.getWarningText()) blk.setWarningText(msg);
          warnings.push(msg);
        }
      } else if (t === 'gdsf_logic_op') {
        if (!blk.getInputTargetBlock('A') || !blk.getInputTargetBlock('B')) {
          const msg = '逻辑运算（并且/或者）两侧都必须连接布尔条件积木';
          blk.setWarningText(msg);
          errors.push(msg);
        }
      } else if (t === 'gdsf_logic_not') {
        if (!blk.getInputTargetBlock('CHILD')) {
          const msg = '「不满足 (NOT)」必须连接一个布尔条件积木';
          blk.setWarningText(msg);
          errors.push(msg);
        }
      } else if (t === 'gdsf_cmp') {
        const a = blk.getInputTargetBlock('A');
        const b = blk.getInputTargetBlock('B');
        if (!a || !b) {
          const msg = '数值比较两侧都必须连接数值积木';
          blk.setWarningText(msg);
          errors.push(msg);
        } else {
          const aChk = a.outputConnection && a.outputConnection.getCheck();
          const bChk = b.outputConnection && b.outputConnection.getCheck();
          if ((aChk && !aChk.includes('Number')) || (bChk && !bChk.includes('Number'))) {
            const msg = '类型错误：数值比较两侧必须均为数值，禁止连接布尔值或字符串';
            blk.setWarningText(msg);
            errors.push(msg);
          }
        }
      } else if (t === 'gdsf_math') {
        const a = blk.getInputTargetBlock('A');
        const b = blk.getInputTargetBlock('B');
        if (!a || !b) {
          const msg = '数学运算两侧都必须连接数值积木';
          blk.setWarningText(msg);
          errors.push(msg);
        } else if (blk.getFieldValue('OP') === 'div' && b.type === 'gdsf_number' && Number(b.getFieldValue('NUM')) === 0) {
          const msg = '除数不能为 0（运行时会保守跳过）';
          blk.setWarningText(msg);
          errors.push(msg);
        }
      } else if (t.startsWith('gdsf_ext_agg__')) {
        if (!blk.getInputTargetBlock('PRED')) {
          const msg = '集合聚合积木缺少「对每件元素 e 计算」表达式';
          blk.setWarningText(msg);
          errors.push(msg);
        }
      } else if (t === 'gdsf_neg') {
        if (!blk.getInputTargetBlock('CHILD')) {
          const msg = '「取负」必须连接一个数值积木';
          blk.setWarningText(msg);
          errors.push(msg);
        }
      } else if (
        t === 'gdsf_cond_affix' || t === 'gdsf_cond_set' ||
        t === 'gdsf_cond_mastery_bonus' || t === 'gdsf_cond_skill_bonus' || t === 'gdsf_cond_skill_mod' ||
        t === 'gdsf_val_mastery_bonus' || t === 'gdsf_val_skill_bonus'
      ) {
        if (!Array.isArray(blk.gdsfRecords_) || blk.gdsfRecords_.length === 0) {
          const msg = '尚未选择具体的词缀 / 套装 / 技能，请点击标签选择';
          blk.setWarningText(msg);
          warnings.push(msg);
        }
      }
    }

    postToHost({ type: 'validation_status', errors, warnings });
    return { errors, warnings };
  }

  function postPerfLog(msg) {
    postToHost({ type: 'perf_log', message: msg });
  }

  function loadRuleIntoWorkspace(payload) {
    if (emitDebounceTimer) {
      clearTimeout(emitDebounceTimer);
      emitDebounceTimer = null;
      pendingEvMeta = '';
    }
    const t0 = performance.now();
    let tClear = t0, tBuild = t0, tRender = t0;
    suppressEvents = true;
    const hasBlocklyEvents = typeof Blockly !== 'undefined' && Blockly.Events &&
      typeof Blockly.Events.disable === 'function' && typeof Blockly.Events.enable === 'function';
    // 关键：使用 Blockly.Events.disable() 从源头禁止加载积木入队异步事件，彻底消除切换规则后的事件风暴
    if (hasBlocklyEvents) Blockly.Events.disable();
    try {
      workspace.clear();
      tClear = performance.now();
      const isPrecision = payload && payload.category === 'precision';
      const root = mkBlock(isPrecision ? 'gdsf_rule_precision' : 'gdsf_rule_general');
      if (isPrecision) root.setFieldValue(payload.targetBaseName || '未指定装备', 'BASE_NAME');
      root.moveBy(28, 28);
      connectStmtList(root, 'BODY', (payload && payload.statements) || []);
      tBuild = performance.now();
      workspace.render();
      tRender = performance.now();
    } finally {
      if (hasBlocklyEvents) Blockly.Events.enable();
      suppressEvents = false;
    }
    validateWorkspace();
    const tEnd = performance.now();
    const seq = (payload && payload.switchSeq) || 0;
    const rname = (payload && payload.ruleName) || '';
    const blkCount = workspace ? workspace.getAllBlocks(false).length : 0;
    postPerfLog(
      `loadRule switchSeq=${seq} rule='${rname}' blocks=${blkCount} ` +
      `clear=${(tClear - t0).toFixed(2)}ms build=${(tBuild - tClear).toFixed(2)}ms ` +
      `render=${(tRender - tBuild).toFixed(2)}ms validate=${(tEnd - tRender).toFixed(2)}ms ` +
      `total=${(tEnd - t0).toFixed(2)}ms`
    );
  }

  function scheduleEmitRuleChanged(evMeta) {
    if (suppressEvents || !workspace) return;
    pendingEvMeta = evMeta || 'change';
    if (emitDebounceTimer) clearTimeout(emitDebounceTimer);
    emitDebounceTimer = setTimeout(() => {
      emitDebounceTimer = null;
      const meta = pendingEvMeta;
      pendingEvMeta = '';
      emitRuleChanged(meta);
    }, 50);
  }

  function emitRuleChanged(evMeta) {
    if (suppressEvents || !workspace) return;
    const t0 = performance.now();
    validateWorkspace();
    const tVal = performance.now();
    const pRoots = workspace.getBlocksByType('gdsf_rule_precision', false);
    const gRoots = workspace.getBlocksByType('gdsf_rule_general', false);
    const root = (pRoots && pRoots.length > 0) ? pRoots[0] : (gRoots && gRoots.length > 0 ? gRoots[0] : null);
    if (!root) return;
    const stmts = stmtChainToAst(root.getInputTargetBlock('BODY'));
    const tAst = performance.now();
    postToHost({ type: 'rule_changed', statements: stmts });
    const tEnd = performance.now();
    postPerfLog(
      `emitRuleChanged ev=${evMeta || 'manual'} val=${(tVal - t0).toFixed(2)}ms ` +
      `ast=${(tAst - tVal).toFixed(2)}ms post=${(tEnd - tAst).toFixed(2)}ms total=${(tEnd - t0).toFixed(2)}ms`
    );
  }

  window.GdsfEditor = {
    init: function (divId) {
      defineBuiltinBlocks();

      const darkTheme = Blockly.Theme.defineTheme('gdsfDark', {
        base: Blockly.Themes.Classic,
        componentStyles: {
          workspaceBackgroundColour: '#0F1217',
          toolboxBackgroundColour: '#171B22',
          toolboxForegroundColour: '#EDF1F7',
          flyoutBackgroundColour: '#1A202B',
          flyoutForegroundColour: '#EDF1F7',
          flyoutOpacity: 0.97,
          scrollbarColour: '#364156',
          insertionMarkerColour: '#D4AF37',
          insertionMarkerOpacity: 0.45,
        },
      });

      workspace = Blockly.inject(divId, {
        toolbox: buildToolbox(),
        theme: darkTheme,
        grid: { spacing: 24, length: 3, colour: '#222938', snap: true },
        zoom: { controls: true, wheel: true, startScale: 0.95, maxScale: 2.0, minScale: 0.4 },
        trashcan: true,
        sounds: false,
      });

      workspace.addChangeListener((ev) => {
        if (ev.isUiEvent || suppressEvents) return;
        scheduleEmitRuleChanged(`${ev.type || '?'}(grp=${(ev.group || '').slice(0, 8)})`);
      });

      if (window.chrome && window.chrome.webview) {
        window.chrome.webview.addEventListener('message', (event) => {
          let msg = event.data;
          if (typeof msg === 'string') {
            try { msg = JSON.parse(msg); } catch (_) { return; }
          }
          if (!msg || !msg.type) return;

          if (msg.type === 'set_schema') {
            applyRuntimeSchema(msg.schema);
          } else if (msg.type === 'set_providers') {
            registerDynamicProviderBlocks(msg.providers || []);
            workspace.updateToolbox(buildToolbox());
          } else if (msg.type === 'load_rule') {
            loadRuleIntoWorkspace(msg);
          } else if (msg.type === 'catalog_picked') {
            const blk = workspace.getBlockById(msg.blockId);
            if (blk) {
              blk.gdsfRecords_ = Array.isArray(msg.records) ? msg.records : [];
              blk.setFieldValue(msg.displayLabel || '点击选择...', 'LABEL');
              emitRuleChanged();
            }
          }
        });
      }

      loadRuleIntoWorkspace({ category: 'general', statements: [] });
      postToHost({ type: 'ready' });
    },
  };
  if (typeof globalThis !== 'undefined') {
    globalThis.__GDSF_TEST_API__ = {
      applyRuntimeSchema,
      registerDynamicProviderBlocks,
      defineBuiltinBlocks,
      buildToolbox,
      exprBlockToAst,
      exprAstToBlock,
      setWorkspaceForTest: (ws) => { workspace = ws; },
      NUMERIC_METRIC_SPECS,
    };
  }
})();
