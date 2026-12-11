// 自动化门禁：基于 GDSuperFilter.dll 导出的权威 Schema，校验：
// 1. gdsf_blocks.js 中「快捷数值比较积木」与「自定义公式取值积木」严格 1:1 双向一致；
// 2. 下拉选项全部由 DLL Schema 动态填充（不再硬编码 Grim Dawn ID）；
// 3. 统一自描述 Provider 的标量函数 + V2 集合聚合积木 (all_of/max_of/count_of) + 元素 e 属性往返无损。
import fs from 'node:fs';
import path from 'node:path';
import vm from 'node:vm';
import { fileURLToPath } from 'node:url';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const repoRoot = path.resolve(__dirname, '..');
const blocksPath = path.resolve(repoRoot, 'app/GDSuperFilter.App/Assets/blockly/gdsf_blocks.js');
const schemaPath = path.resolve(repoRoot, 'app/GDSuperFilter.Core/Resources/fallback_runtime_schema.json');

const code = fs.readFileSync(blocksPath, 'utf8');
const schema = JSON.parse(fs.readFileSync(schemaPath, 'utf8'));

const blockDefs = new Map();

class MockField {
  constructor(val) { this.value_ = val; }
  getValue() { return this.value_; }
  setValue(v) { this.value_ = v; }
}
class MockDropdown extends MockField {
  constructor(opts, validator) {
    super(Array.isArray(opts) && opts.length > 0 ? opts[0][1] : '');
    this.options_ = opts || [];
    this.validator_ = validator || null;
  }
  setValue(v) {
    const next = this.validator_ ? this.validator_(v) : v;
    this.value_ = next;
  }
}
class MockNumber extends MockField {
  constructor(val) { super(val ?? 0); }
}
class MockLabel extends MockField {
  constructor(val) { super(val ?? ''); }
}

class MockCheckbox extends MockField {
  constructor(val) { super(val ?? 'FALSE'); }
}

class MockInput {
  constructor(name, kind) {
    this.name = name;
    this.kind = kind;
    this.check_ = null;
    this.visible_ = true;
    this.fields_ = [];
    this.targetBlock_ = null;
    this.connection = {
      connect: (childConn) => { this.targetBlock_ = childConn.sourceBlock_; },
    };
  }
  setCheck(c) { this.check_ = c; return this; }
  setVisible(v) { this.visible_ = !!v; return this; }
  appendField(f, name) {
    if (name) this.fields_.push({ name, field: f });
    return this;
  }
}

class MockBlock {
  constructor(type) {
    this.type = type;
    this.id = `blk_${Math.random().toString(36).slice(2, 8)}`;
    this.fields = new Map();
    this.fieldObjs = new Map();
    this.dropdowns = new Map();
    this.inputs = new Map();
    this.outputCheck = null;
    this.hasOutput = false;
    this.gdsfRecords_ = [];
    this.outputConnection = {
      sourceBlock_: this,
      getCheck: () => (Array.isArray(this.outputCheck) ? this.outputCheck : (this.outputCheck ? [this.outputCheck] : null)),
    };
  }
  initSvg() {}
  setOutput(has, check) { this.hasOutput = !!has; this.outputCheck = check ?? null; }
  setColour() {}
  setTooltip() {}
  setDeletable() {}
  setMovable() {}
  setInputsInline() {}
  setPreviousStatement() {}
  setNextStatement() {}
  setMutator() {}
  setWarningText() {}
  appendDummyInput(name = '') {
    const inp = new MockInput(name, 'dummy');
    this.inputs.set(name || `dummy_${this.inputs.size}`, inp);
    const self = this;
    const orig = inp.appendField.bind(inp);
    inp.appendField = (f, fname) => {
      orig(f, fname);
      if (fname && typeof f === 'object' && f !== null) {
        self.fields.set(fname, f.getValue());
        self.fieldObjs.set(fname, f);
        if (f.options_) self.dropdowns.set(fname, f.options_);
      }
      return inp;
    };
    return inp;
  }
  appendValueInput(name) {
    const inp = new MockInput(name, 'value');
    this.inputs.set(name, inp);
    return inp;
  }
  appendStatementInput(name) {
    const inp = new MockInput(name, 'stmt');
    this.inputs.set(name, inp);
    return inp;
  }
  getInput(name) { return this.inputs.get(name) || null; }
  getInputTargetBlock(name) { const inp = this.inputs.get(name); return inp ? inp.targetBlock_ : null; }
  getFieldValue(name) {
    if (this.fieldObjs.has(name)) return this.fieldObjs.get(name).getValue();
    return this.fields.has(name) ? this.fields.get(name) : '';
  }
  setFieldValue(val, name) {
    this.fields.set(name, val);
    if (this.fieldObjs.has(name)) this.fieldObjs.get(name).setValue(val);
  }
}

function instantiateBlock(type) {
  const def = blockDefs.get(type);
  if (!def) throw new Error(`未注册积木类型: ${type}`);
  const blk = new MockBlock(type);
  if (typeof def === 'function') {
    def.call(blk);
  } else if (def && typeof def.init === 'function') {
    def.init.call(blk);
  } else if (def && def.json) {
    const j = def.json;
    if (j.output !== undefined) blk.setOutput(true, j.output);
    for (const arg of j.args0 || []) {
      if (arg.type === 'field_dropdown') {
        blk.fields.set(arg.name, arg.options[0][1]);
        blk.dropdowns.set(arg.name, arg.options);
      } else if (arg.type === 'field_number') {
        blk.fields.set(arg.name, arg.value ?? 0);
      } else if (arg.type === 'field_label_serializable') {
        blk.fields.set(arg.name, arg.text ?? '');
      } else if (arg.type === 'input_value') {
        const inp = blk.appendValueInput(arg.name);
        if (arg.check !== undefined) inp.setCheck(arg.check);
      }
    }
  }
  return blk;
}

const mockBlockly = {
  Field: MockField,
  FieldDropdown: MockDropdown,
  FieldNumber: MockNumber,
  FieldLabelSerializable: MockLabel,
  FieldTextInput: MockField,
  FieldCheckbox: MockCheckbox,
  icons: { MutatorIcon: function () {} },
  Blocks: new Proxy({}, {
    set(_t, prop, val) { blockDefs.set(String(prop), val); return true; },
    get(_t, prop) { return blockDefs.get(String(prop)); },
  }),
  defineBlocksWithJsonArray(arr) {
    for (const j of arr) blockDefs.set(j.type, { json: j });
  },
};

const sandbox = {
  window: {},
  Blockly: mockBlockly,
  globalThis: {},
  console,
  Array, Object, Map, Set, Number, String, Boolean, Math, JSON, parseInt, parseFloat, isNaN, isFinite,
};
sandbox.globalThis = sandbox;
vm.runInNewContext(code, sandbox, { filename: blocksPath });

const api = sandbox.__GDSF_TEST_API__;
if (!api) throw new Error('gdsf_blocks.js 未暴露 __GDSF_TEST_API__');

api.setWorkspaceForTest({ newBlock: (t) => instantiateBlock(t), updateToolbox: () => {} });
api.applyRuntimeSchema(schema);

const toolbox = api.buildToolbox();
const shortcutCats = toolbox.contents.filter((c) => !c.name.includes('分支与输出') && !c.name.includes('逻辑与自定义公式') && !c.name.includes('外部扩展函数'));
const formulaCat = toolbox.contents.find((c) => c.name.includes('逻辑与自定义公式'));
if (!formulaCat) throw new Error('未找到「逻辑与自定义公式」工具箱分类');

const shortcutTypes = new Set(shortcutCats.flatMap((c) => c.contents.map((b) => b.type)));
const formulaTypes = new Set(formulaCat.contents.map((b) => b.type));

const errors = [];
const assert = (cond, msg) => { if (!cond) errors.push(msg); };

// 0. 校验 Blockly 下拉选项 100% 由 DLL Schema 注入
const resBlk = instantiateBlock('gdsf_cond_resist');
const resOpts = resBlk.dropdowns.get('RTYPE') || [];
assert(resOpts.length === schema.enums.resist_type.length && resOpts.length >= 15,
  `抗性下拉选项应与 DLL Schema 一致 (期望=${schema.enums.resist_type.length}, 实际=${resOpts.length})`);
assert(resOpts.some((o) => o[1] === '4' && o[0].includes('穿刺')), '抗性下拉缺少 Game.dll 实证穿刺抗性 ID=4');

// 1. 强类型连接检查：gdsf_cmp 左右插槽必须严格为 'Number'
const cmpBlk = instantiateBlock('gdsf_cmp');
assert(cmpBlk.getInput('A')?.check_ === 'Number', `gdsf_cmp.A 必须严格为 Number`);
assert(cmpBlk.getInput('B')?.check_ === 'Number', `gdsf_cmp.B 必须严格为 Number`);

// 2. 收集全部快捷数值比较积木
const numericShortcutTypes = new Set();
for (const t of shortcutTypes) {
  const b = instantiateBlock(t);
  const ast = api.exprBlockToAst(b);
  const opOpts = b.dropdowns.get('OP');
  const supportsOrdering = Array.isArray(opOpts) && opOpts.some((o) => o[1] === 'ge' || o[1] === 'gt');
  if (b.outputCheck === 'Boolean' && ast && ast.kind === 'cmp' && supportsOrdering) {
    numericShortcutTypes.add(t);
  }
}

// 3. 收集全部自定义公式属性取值积木
const pureFormulaOps = new Set(['gdsf_logic_op', 'gdsf_logic_not', 'gdsf_cmp', 'gdsf_math', 'gdsf_neg', 'gdsf_number', 'gdsf_const_bool']);
const formulaValueTypes = new Set();
for (const t of formulaTypes) {
  if (pureFormulaOps.has(t)) continue;
  const b = instantiateBlock(t);
  assert(b.outputCheck === 'Number', `公式属性积木 ${t} 输出类型必须为 Number，实际=${b.outputCheck}`);
  formulaValueTypes.add(t);
}

// 4-5. 双向 1:1 对齐检查
for (const condType of numericShortcutTypes) {
  const expectedValType = condType.replace(/^gdsf_cond_/, 'gdsf_val_');
  assert(formulaValueTypes.has(expectedValType), `[方向A失败] 快捷积木 ${condType} 缺少对应公式积木 ${expectedValType}`);
  if (!formulaValueTypes.has(expectedValType)) continue;
  const cb = instantiateBlock(condType);
  const vb = instantiateBlock(expectedValType);
  for (const [fname, opts] of cb.dropdowns.entries()) {
    if (fname === 'OP' || fname === 'QUALITY') continue;
    const vOpts = vb.dropdowns.get(fname);
    assert(Array.isArray(vOpts), `[选项不一致] ${expectedValType} 缺少下拉框 ${fname}`);
    if (Array.isArray(vOpts)) {
      assert(JSON.stringify(opts.map((o) => o[1])) === JSON.stringify(vOpts.map((o) => o[1])),
        `[选项值漂移] ${condType}.${fname} 与 ${expectedValType}.${fname}`);
    }
  }
}
for (const valType of formulaValueTypes) {
  const expectedCondType = valType.replace(/^gdsf_val_/, 'gdsf_cond_');
  assert(numericShortcutTypes.has(expectedCondType), `[方向B失败] 公式积木 ${valType} 缺少对应快捷积木 ${expectedCondType}`);
}

    // 6. 15 对双向 AST 无损往返校验（含种族歧视伤害 racial_dmg）
assert(numericShortcutTypes.size === 15 && formulaValueTypes.size === 15,
  `期望 15 对双向同源数值积木，实际快捷=${numericShortcutTypes.size}, 公式=${formulaValueTypes.size}`);

// 6.5 校验品质与部位枚举严格仅包含装备（排除设计图/任务品/镶嵌物/药水）
const qVals = new Set((schema.enums.quality || []).map((o) => String(o.value)));
assert(!qVals.has('5') && !qVals.has('6') && !qVals.has('7') && !qVals.has('8') && !qVals.has('9'),
  'enums.quality 严禁混入任务物品/镶嵌物/药水/图纸或错误ID 9');
const slotVals = new Set((schema.enums.slot || []).map((o) => String(o.value)));
assert(!slotVals.has('item:11') && !slotVals.has('item:12') && !slotVals.has('item:16'),
  'enums.slot 严禁混入遗物/图纸/镶嵌物');

for (const spec of api.NUMERIC_METRIC_SPECS) {
  const cb = instantiateBlock(spec.condType);
  const vb = instantiateBlock(spec.valType);
  if (spec.id === 'mastery_bonus' || spec.id === 'skill_bonus') {
    cb.gdsfRecords_ = ['records/skills/playerclass01/cadence.dbr'];
    vb.gdsfRecords_ = ['records/skills/playerclass01/cadence.dbr'];
    cb.setFieldValue('节奏打击', 'LABEL');
    vb.setFieldValue('节奏打击', 'LABEL');
  }
  const cAst = api.exprBlockToAst(cb);
  const vAst = api.exprBlockToAst(vb);
  assert(JSON.stringify(cAst.left) === JSON.stringify(vAst), `[AST不等价] ${spec.condType}.left 与 ${spec.valType}`);
  const cBack = api.exprAstToBlock(cAst);
  const vBack = api.exprAstToBlock(vAst);
  assert(cBack && cBack.type === spec.condType, `[快捷往返失败] ${spec.condType}`);
  assert(vBack && vBack.type === spec.valType, `[公式往返失败] ${spec.valType}`);
}

// 7. 标准外部仓库契约 (stash) 零外部依赖直接由 GDSuperFilter.dll Schema 提供 + 动态自定义 Provider 共存往返校验
const stdExtTb = toolbox.contents.find((c) => c.name.includes('外部扩展函数'));
assert(!!stdExtTb, '仅加载 GDSuperFilter.dll Schema（未扫描任何外部 DLL）时也必须直接出现「外部扩展函数」分类');
const stdExtTypes = new Set((stdExtTb?.contents || []).map((b) => b.type));
assert(stdExtTypes.has('gdsf_ext_ready__stash'), 'Schema 标准契约缺少 gdsf_ext_ready__stash');
assert(stdExtTypes.has('gdsf_ext__stash__count_same_base'), 'Schema 标准契约缺少 gdsf_ext__stash__count_same_base');
assert(stdExtTypes.has('gdsf_ext_agg__stash__same_base'), 'Schema 标准契约缺少 gdsf_ext_agg__stash__same_base');
assert(stdExtTypes.has('gdsf_elem_prop'), 'Schema 标准契约存在集合接口时必须提供「集合元素 e 的属性」积木');

// 传入空动态扩展列表时，标准 stash 契约积木绝不能被清空
api.registerDynamicProviderBlocks([]);
const afterEmptyTb = api.buildToolbox().contents.find((c) => c.name.includes('外部扩展函数'));
const afterEmptyTypes = new Set((afterEmptyTb?.contents || []).map((b) => b.type));
assert(afterEmptyTypes.has('gdsf_ext__stash__count_same_base') && afterEmptyTypes.has('gdsf_ext_agg__stash__same_base'),
  'registerDynamicProviderBlocks([]) 不得清空 Schema 标准 stash 契约积木');

// 校验标准 stash 契约标量与聚合（含空仓默认值）无损往返
const stdMaxAst = {
  kind: 'agg_ext',
  op: 'max',
  providerId: 'stash',
  fnName: 'same_base',
  argTypes: ['int32', 'int32'],
  args: [{ kind: 'const_int', intVal: 0 }, { kind: 'const_int', intVal: 0 }],
  lambdaParam: 'e',
  lambdaBody: {
    kind: 'binop',
    op: 'add',
    left: { kind: 'char_stat', attrType: 21, mode: 0, ctxSlot: 1 },
    right: { kind: 'char_stat', attrType: 23, mode: 0, ctxSlot: 1 },
  },
  right: { kind: 'const_num', numVal: -999999 },
};
const restoredStdMax = api.exprAstToBlock(stdMaxAst);
assert(restoredStdMax && restoredStdMax.type === 'gdsf_ext_agg__stash__same_base', '标准 stash max_of 应还原为集合聚合积木');
const stdMaxRt = api.exprBlockToAst(restoredStdMax);
assert(stdMaxRt.providerId === 'stash' && stdMaxRt.fnName === 'same_base' && stdMaxRt.right?.numVal === -999999,
  '标准 stash max_of(default: -999999) 往返必须无损');

// 追加额外自定义 Provider 时，标准 stash 契约与自定义 Provider 必须共存
api.registerDynamicProviderBlocks([
  {
    providerId: 'sample_stash',
    displayName: '示例外部仓库',
    functions: [
      { name: 'count_current_item', displayName: '数量', returnType: 'int32', args: [{ name: 'scope', type: 'int32', default: 0, options: [{ label: 'SC', value: 0 }] }] },
      { name: 'same_base', displayName: '同底材集合', returnType: 'collection', args: [{ name: 'scope', type: 'int32', default: 0, options: [{ label: 'SC', value: 0 }, { label: 'All', value: 1 }] }] },
    ],
  },
]);
const extTb = api.buildToolbox().contents.find((c) => c.name.includes('外部扩展函数'));
assert(!!extTb, '注册外部 Provider 后缺少「外部扩展函数」工具箱分类');
const extTypes = new Set((extTb?.contents || []).map((b) => b.type));
assert(extTypes.has('gdsf_ext__stash__count_same_base') && extTypes.has('gdsf_ext_agg__stash__same_base'), '标准 stash 契约应与动态扩展共存');
assert(extTypes.has('gdsf_ext__sample_stash__count_current_item'), '缺少外部标量积木');
assert(extTypes.has('gdsf_ext_agg__sample_stash__same_base'), '缺少外部集合聚合积木');
assert(extTypes.has('gdsf_elem_prop'), '存在集合接口时必须提供「集合元素 e 的属性」积木');

const aggBlk = instantiateBlock('gdsf_ext_agg__sample_stash__same_base');
assert(aggBlk.outputCheck === 'Boolean' && aggBlk.getInput('PRED')?.check_ === 'Boolean', 'all_of 默认输入输出均为 Boolean');
assert(aggBlk.getInput('DEF_ROW')?.visible_ === false, 'all_of 应隐藏空仓默认值行');
aggBlk.setFieldValue('max', 'AGG_OP');
assert(aggBlk.outputCheck === 'Number' && aggBlk.getInput('PRED')?.check_ === 'Number', 'max_of 输入输出应自动切换为 Number');
assert(aggBlk.getInput('DEF_ROW')?.visible_ === true, 'max_of 应显示空仓默认值行');
aggBlk.setFieldValue('count', 'AGG_OP');
assert(aggBlk.outputCheck === 'Number' && aggBlk.getInput('PRED')?.check_ === 'Boolean', 'count_of 输入 Boolean / 输出 Number');
assert(aggBlk.getInput('DEF_ROW')?.visible_ === false, 'count_of 应隐藏空仓默认值行');

const maxWithDefaultAst = {
  kind: 'agg_ext',
  op: 'max',
  providerId: 'sample_stash',
  fnName: 'same_base',
  argTypes: ['int32'],
  args: [{ kind: 'const_int', intVal: 0 }],
  lambdaParam: 'e',
  lambdaBody: {
    kind: 'binop',
    op: 'add',
    left: { kind: 'char_stat', attrType: 21, mode: 0, ctxSlot: 1 },
    right: { kind: 'char_stat', attrType: 23, mode: 0, ctxSlot: 1 },
  },
  right: { kind: 'const_num', numVal: -999999 },
};
const restoredMax = api.exprAstToBlock(maxWithDefaultAst);
assert(restoredMax && restoredMax.type === 'gdsf_ext_agg__sample_stash__same_base', 'max_of(default) 应还原为聚合积木');
const maxRoundTripped = api.exprBlockToAst(restoredMax);
assert(maxRoundTripped.op === 'max' && maxRoundTripped.right?.kind === 'const_num' && maxRoundTripped.right?.numVal === -999999,
  'max_of 空仓默认值 (default: -999999) 往返必须无损');

const elemPropAst = {
  kind: 'agg_ext',
  op: 'all',
  providerId: 'sample_stash',
  fnName: 'same_base',
  argTypes: ['int32'],
  args: [{ kind: 'const_int', intVal: 1 }],
  lambdaParam: 'e',
  lambdaBody: {
    kind: 'cmp',
    op: 'gt',
    left: { kind: 'char_stat', attrType: 21, mode: 0 },
    right: { kind: 'char_stat', attrType: 21, mode: 0, ctxSlot: 1 },
  },
};
const restoredAgg = api.exprAstToBlock(elemPropAst);
assert(restoredAgg && restoredAgg.type === 'gdsf_ext_agg__sample_stash__same_base', 'agg_ext 应还原为真实集合聚合积木而非只读 raw 积木');
const roundTripped = api.exprBlockToAst(restoredAgg);
assert(roundTripped.kind === 'agg_ext' && roundTripped.op === 'all' && roundTripped.lambdaBody?.right?.ctxSlot === 1,
  'agg_ext 与元素 e 属性 (ctxSlot=1) 往返必须无损');

if (errors.length > 0) {
  console.error('[PARITY FAIL]\n' + errors.map((e) => '  - ' + e).join('\n'));
  process.exit(1);
}

console.log(`[PARITY PASS] DLL Schema 驱动 + ${numericShortcutTypes.size} 对双向同源数值积木 + 仅装备枚举 + V3 外部集合聚合/元素 e 往返 100% 通过！`);
