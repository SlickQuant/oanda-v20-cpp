"""Generate the SDK from the pinned OANDA schema plus documented corrections.

Needs Python and clang-format 20.1.8. --check reports drift instead of writing.
"""
import argparse
import copy
import json
import re
from pathlib import Path
from cpp_style import format_cpp, rewrite_tokens, snake

ROOT = Path(__file__).resolve().parents[1]
SPEC = json.loads((ROOT / 'spec/oanda-v20.json').read_text())
D = copy.deepcopy(SPEC['definitions'])
snapshot = ROOT / 'spec/documented-definitions.json'
if snapshot.exists():
    D.update(json.loads(snapshot.read_text())['definitions'])
# The documentation labels liquidity as "integer or decimal if available".
for definition in D.values():
    for field in definition.get('properties', {}).values():
        if field.get('$ref') == '#/definitions/integer or decimal if available':
            field.clear(); field['type'] = 'number'

def ident(s):
    return snake(s).rstrip('_') + '_'

def ref(n): return {'$ref': '#/definitions/' + n}
def obj(**props): return {'type': 'object', 'properties': props}
def array(t): return {'type': 'array', 'items': t}
STR = {'type': 'string'}

# Documentation corrections are kept here, never in generated files.
for name in ['OrderType', 'CancellableOrderType', 'TransactionType', 'TransactionFilter']:
    values = D[name].get('enum', [])
    additions = ['GUARANTEED_STOP_LOSS_ORDER', 'GUARANTEED_STOP_LOSS_ORDER_REJECT'] if 'Transaction' in name else ['GUARANTEED_STOP_LOSS']
    values.extend(v for v in additions if v not in values)
for n, source in [('GuaranteedStopLossOrder', 'StopLossOrder'), ('GuaranteedStopLossOrderRequest', 'StopLossOrderRequest'),
                  ('GuaranteedStopLossOrderTransaction', 'StopLossOrderTransaction'),
                  ('GuaranteedStopLossOrderRejectTransaction', 'StopLossOrderRejectTransaction'),
                  ('GuaranteedStopLossDetails', 'StopLossDetails')]:
    if n not in D: D[n] = copy.deepcopy(D[source])
    D[n]['properties'].pop('guaranteed', None)
    if 'type' in D[n]['properties']:
        D[n]['properties']['type']['enum'] = D['TransactionType' if n.endswith('Transaction') else 'OrderType']['enum']
    if n.endswith('Transaction'):
        D[n]['properties']['guaranteedExecutionPremium'] = STR
for n, schema in D.items():
    if n.endswith('OrderRequest') and 'units' in schema.get('properties', {}):
        schema['properties']['guaranteedStopLossOnFill'] = ref('GuaranteedStopLossDetails')
for n in ['Trade', 'TradeSummary']:
    D[n]['properties']['guaranteedStopLossOrder'] = ref('GuaranteedStopLossOrder')
D['Tag'] = obj(type=STR, name=STR)
D['FinancingDayOfWeek'] = obj(dayOfWeek=STR, daysCharged={'type': 'integer'})
D['InstrumentFinancing'] = obj(longRate=STR, shortRate=STR, financingDaysOfWeek=array(ref('FinancingDayOfWeek')))
D['Instrument']['properties'].update(financing=ref('InstrumentFinancing'), tags=array(ref('Tag')), minimumGuaranteedStopLossDistance=STR)
D['CandlestickResponse'] = obj(instrument=STR, granularity=ref('CandlestickGranularity'), candles=array(ref('Candlestick')))

ops = []
for path, methods in SPEC['paths'].items():
    for method, original in methods.items():
        o = copy.deepcopy(original)
        params = [copy.deepcopy(SPEC['parameters'][p['$ref'].split('/')[-1]]) if '$ref' in p else p for p in o.get('parameters', [])]
        name = o.get('operationId') or ('getOrderBook' if 'orderBook' in path else 'getPositionBook')
        if path.startswith('/accounts/') and path.endswith('/candles'):
            name = 'getAccountInstrumentCandles'
            params.insert(0, dict(name='accountID', **{'in': 'path'}, required=True, type='string'))
        if path == '/pricing/range':
            for p in params:
                if p['name'] == 'instrument': p['in'] = 'query'
        if name == 'getAccountChanges':
            for p in params:
                if p['name'] == 'sinceTransactionID': p['required'] = True
        if name == 'streamPricing':
            params.append(dict(name='includeHomeConversions', **{'in': 'query'}, type='boolean'))
        for p in params:
            enum_name = {'granularity':'CandlestickGranularity','weeklyAlignment':'WeeklyAlignment'}.get(p.get('name'))
            if p.get('name')=='state': enum_name='TradeStateFilter' if 'Trades' in name else 'OrderStateFilter'
            if enum_name:
                p['enum']=D[enum_name]['enum']
            if p.get('name')=='type' and p.get('type')=='array': p['items']=ref('TransactionFilter')
        if name == 'setTradeDependentOrders':
            next(p for p in params if p['in'] == 'body')['schema']['properties']['guaranteedStopLoss'] = ref('GuaranteedStopLossDetails')
        ops.append(dict(name=snake(name), type=name[0].upper()+name[1:], path='/v3'+path, method=method.upper(), params=params, responses=o['responses'], stream='/stream' in path))
latest_params = [dict(name='accountID', **{'in': 'path'}, required=True, type='string'),
                 dict(name='candleSpecifications', **{'in': 'query'}, required=True, type='array', items=STR)]
for p in next(o for o in ops if o['name']=='get_instrument_candles')['params']:
    if p.get('name') in ['smooth','dailyAlignment','alignmentTimezone','weeklyAlignment']: latest_params.append(copy.deepcopy(p))
latest_params.append(dict(name='units', **{'in':'query'}, type='string'))
ops.append(dict(name='get_latest_candles',type='GetLatestCandles',path='/v3/accounts/{accountID}/candles/latest',method='GET',params=latest_params,
                responses={'200':{'schema':obj(latestCandles=array(ref('CandlestickResponse')))}},stream=False))

for o in ops:
    for p in o['params']:
        if p.get('in') == 'body':
            name = o['type'] + 'Body'
            D[name] = p['schema']; p['model'] = name
    success = [v.get('schema',obj()) for k,v in o['responses'].items() if k.startswith('2')]
    response = obj()
    for s in success: response['properties'].update(s.get('properties', {}))
    D[o['type']+'Response'] = response

variants = {
    'Order': [n for n in D if n.endswith('Order') and n != 'Order' and D[n].get('type')=='object'],
    'OrderRequest': [n for n in D if n.endswith('OrderRequest') and n != 'OrderRequest'],
    'Transaction': [n for n in D if n.endswith('Transaction') and n != 'Transaction' and n != 'MT4TransactionHeartbeat'],
}
enums = {}
enum_lists = {}
for name,s in D.items():
    if s.get('enum'):
        enums[name] = s['enum']; enum_lists[tuple(s['enum'])] = name

def cpp(s, context):
    if '$ref' in s: return s['$ref'].split('/')[-1]
    if s.get('enum'):
        key=tuple(s['enum'])
        if key not in enum_lists:
            enum_lists[key]=context;enums[context]=s['enum']
        return enum_lists[key]
    t=s.get('type','object')
    if t=='array': return 'std::vector<'+cpp(s['items'],context+'Item')+'>'
    return {'string':'std::string','integer':'std::int64_t','number':'double','boolean':'bool','object':'Json'}[t]

for name,s in D.items():
    for k,v in s.get('properties',{}).items(): cpp(v,name+k[0].upper()+k[1:])
for o in ops:
    for p in o['params']:
        if p.get('in') in ['path','query']: cpp(p,o['type']+p['name'][0].upper()+p['name'][1:])

files={}
def emit(path, body):
    names = {n: snake(n) for n in D.keys() | enums.keys()}
    names.update({n + 'Value': snake(n) + '_value' for n in enums})
    names.update({o['type'] + 'Request': snake(o['type']) + '_request' for o in ops})
    names.update({n: snake(n) for n in ['Json', 'Field', 'EnumValue', 'UnknownObject', 'WireRequest', 'Endpoint', 'Result']})
    content = '// Generated by tools/generate.py. Edit the generator, not this file.\n' + rewrite_tokens(body, names)
    files[path] = format_cpp(content, path)

header='#pragma once\n#include <oanda/v20/types.hpp>\nnamespace oanda::v20 {\n'
for name,values in enums.items():
    vals=[snake(re.sub(r'\W','_',v)) for v in values]
    # C++ keywords plus GCC's gnu++ predefined macros (unix, linux).
    vals=[v+'_' if v in {'default','long','short','true','false','new','delete','class','return','unix','linux'} else v for v in vals]
    header+='enum class '+name+'Value { '+', '.join(vals)+' };\nusing '+name+' = EnumValue<'+name+'Value>;\n'
    header+='template<> inline std::string enum_text('+name+'Value v) { switch(v) {\n'
    for v,n in zip(values,vals): header+='case '+name+'Value::'+n+': return '+json.dumps(v)+';\n'
    header+='} throw std::invalid_argument("Invalid enum value"); }\n'
for name,s in D.items():
    if name in variants or s.get('type')=='object': header+='struct '+name+';\nvoid to_json(Json&, const '+name+'&); void from_json(const Json&, '+name+'&);\n'
    elif name not in enums: header+='using '+name+' = '+cpp(s,name)+';\n'

ordered=[]; visiting=set();done=set()
def deps(s):
    if '$ref' in s: return [s['$ref'].split('/')[-1]]
    if s.get('type')=='array': return deps(s['items'])
    return []
def visit(n):
    if n in done or n in enums or D[n].get('type')!='object': return
    if n in visiting: raise RuntimeError('Cyclic schema: '+n)
    visiting.add(n)
    for dep in variants.get(n,[]) + [d for v in D[n].get('properties',{}).values() for d in deps(v)]: visit(dep)
    visiting.remove(n);done.add(n);ordered.append(n)
for n in D: visit(n)

serializers=[]
for name in ordered:
    if name in variants:
        alts=variants[name]
        header+='struct '+name+' {\n    std::variant<UnknownObject, '+', '.join(alts)+'> value_;\n'
        header+='    '+name+'() = default;\n    template<class T> requires ('+' || '.join('std::same_as<std::remove_cvref_t<T>, '+a+'>' for a in ['UnknownObject']+alts)+')\n    '+name+'(T&& v) : value_(std::forward<T>(v)) {}\n};\n'
        impl='void to_json(Json& j, const '+name+'& v) { std::visit([&](const auto& x){ j=x; }, v.value_); }\n'
        impl+='void from_json(const Json& j, '+name+'& v) { require_object(j); auto type=j.value("type",std::string{});\n'
        for alt in alts:
            tag=snake(alt.removesuffix('Transaction') if name=='Transaction' else alt.removesuffix('Request').removesuffix('Order')).upper()
            # Transaction tags use *_ORDER, *_ORDER_REJECT, etc.
            impl+='if(type=='+json.dumps(tag)+') { v.value_=j.get<'+alt+'>(); return; }\n'
        impl+='v.value_=UnknownObject{j}; }\n'
        serializers.append(impl); continue
    props=D[name].get('properties',{})
    header+='struct '+name+' {\n'
    for k,s in props.items():
        typ=cpp(s,name+k[0].upper()+k[1:]); init=''
        if k=='type' and (name.endswith('OrderRequest') or name.endswith('Order') or name.endswith('Transaction') or name.endswith('Heartbeat')):
            tag=snake(name.removesuffix('Transaction') if name.endswith('Transaction') else name.removesuffix('Request').removesuffix('Order')).upper()
            if name.endswith('Heartbeat'): tag='HEARTBEAT'
            init='{'+json.dumps(tag)+'}'
        header+='    Field<'+typ+'> '+ident(k)+init+';\n'
    # extra_ stays null unless the server sent undeclared keys, so decoding copies only those keys.
    header+='    Json extra_;\n};\n'
    impl='void to_json(Json& j, const '+name+'& v) { const bool extra=v.extra_.is_object() && !v.extra_.empty();\n'
    impl+='j=extra ? v.extra_ : Json::object();\n'
    for k in props: impl+='write_field(j,'+json.dumps(k)+',v.'+ident(k)+',extra);\n'
    impl+='}\nvoid from_json(const Json& j, '+name+'& v) { require_object(j); std::size_t known=0;\n'
    for k in props: impl+='known+=read_field(j,'+json.dumps(k)+',v.'+ident(k)+');\n'
    impl+='read_extra(j,known,{'+','.join(json.dumps(k) for k in props)+'},v.extra_); }\n';serializers.append(impl)
header+='}\n';emit('include/oanda/v20/models.hpp',header)
for i in range(0,len(serializers),16):
    emit(f'src/models_{i//16:02}.cpp','#include <oanda/v20/models.hpp>\nnamespace oanda::v20 {\n'+''.join(serializers[i:i+16])+'}\n')

ep='#pragma once\n#include <oanda/v20/models.hpp>\nnamespace oanda::v20 {\nstruct WireRequest { std::string method_, target_, body_; bool stream_=false; std::vector<std::pair<std::string,std::string>> headers_; };\ntemplate<class T> struct Endpoint;\n'
bindings='#include <oanda/v20/endpoints.hpp>\n#include <oanda/v20/detail.hpp>\nnamespace oanda::v20 {\n'
methods=''
manifest=[]
for o in ops:
    typ=o['type'];req=typ+'Request';resp=typ+'Response'
    ep+='struct '+req+' {\n'
    for p in sorted(o['params'],key=lambda p:p.get('in')=='header'):
        loc=p.get('in');n=p.get('name')
        if loc=='header' and n!='ClientRequestID': continue
        t=p.get('model') if loc=='body' else cpp(p,typ+n[0].upper()+n[1:])
        member='body_' if loc=='body' else ident(n[0].lower()+n[1:])
        if not p.get('required') and loc!='body': t='Field<'+t+'>'
        ep+='    '+t+' '+member+'{};\n'
    ep+='};\ntemplate<> struct Endpoint<'+req+'> { using response_type='+resp+'; static WireRequest build(const '+req+'&); };\n'
    bindings+='WireRequest Endpoint<'+req+'>::build(const '+req+'& r) { WireRequest w{'+json.dumps(o['method'])+','+json.dumps(o['path'])+',{},'+str(o['stream']).lower()+'};\n'
    for p in o['params']:
        loc=p.get('in');n=p.get('name');member='body_' if loc=='body' else ident(n[0].lower()+n[1:])
        if loc=='path': bindings+='detail::path(w.target_,'+json.dumps('{'+n+'}')+',r.'+member+');\n'
        if loc=='query':
            if p.get('required'): bindings+='detail::required_query(w.target_,'+json.dumps(n)+',r.'+member+');\n'
            else: bindings+='detail::query(w.target_,'+json.dumps(n)+',r.'+member+');\n'
        if loc=='body': bindings+='w.body_=Json(r.body_).dump();\n'
        if loc=='header' and n=='ClientRequestID': bindings+='detail::header(w.headers_,"ClientRequestID",r.client_request_id_);\n'
    bindings+='return w; }\n'
    if not o['stream']:
        n=o['name']
        methods+='Result<'+resp+'> '+n+'('+req+' request = {}) const { return execute(std::move(request)); }\n'
        methods+='void async_'+n+'('+req+' request, std::function<void(Result<'+resp+'>)> callback, boost::asio::any_io_executor executor = {}) const { async_execute(std::move(request),std::move(callback),std::move(executor)); }\n'
        methods+='boost::asio::awaitable<Result<'+resp+'>> co_'+n+'('+req+' request = {}) const { return co_execute(std::move(request)); }\n'
    entry={k:o[k] for k in ['name','method','path','stream']}
    entry.update(request_type=snake(req),response_type=snake(resp),
                 public_api=('stream::pricing' if o['name']=='stream_pricing' else 'stream::transactions') if o['stream'] else 'client::'+o['name'],
                 contract_test='coverage.every_endpoint_has_wire_and_decoder_contract')
    manifest.append(entry)
ep+='}\n';bindings+='}\n'
emit('include/oanda/v20/endpoints.hpp',ep);emit('src/endpoints.cpp',bindings);emit('include/oanda/v20/client_methods.inc',methods)
files['spec/coverage.json']=json.dumps(manifest,indent=2)+'\n'

parser=argparse.ArgumentParser();parser.add_argument('--check',action='store_true');args=parser.parse_args()
bad=[]
# Model shards from an earlier, larger run would be globbed into the build and duplicate symbols.
for stale in sorted((ROOT/'src').glob('models_*.cpp')):
    if stale.relative_to(ROOT).as_posix() not in files:
        if args.check: bad.append(stale.relative_to(ROOT).as_posix())
        else: stale.unlink()
for path,content in files.items():
    dest=ROOT/path
    if args.check:
        if not dest.exists() or dest.read_text()!=content: bad.append(path)
    else:
        if not dest.exists() or dest.read_text()!=content:
            dest.parent.mkdir(parents=True,exist_ok=True);dest.write_text(content,encoding='utf-8',newline='\n')
if bad: raise SystemExit('Generated files differ: '+', '.join(bad))
print(f'{len(ops)} endpoint bindings, {len(ordered)} object models, {len(enums)} enums; '+('verified' if args.check else 'generated'))
