"""Refresh normalized model shapes from OANDA's published definition pages.

Maintainer tool: needs beautifulsoup4, which generation and builds do not.
Review the snapshot diff before regenerating.
"""
import concurrent.futures
import datetime
import json
import re
import urllib.request
from pathlib import Path
from bs4 import BeautifulSoup

ROOT=Path(__file__).resolve().parents[1]
PAGES=['account','instrument','order','trade','position','transaction','pricing','pricing-common','primitives']
def schema_type(text):
    text=text.strip()
    if text == 'integer or decimal if available': return {'type':'number'}
    if text.startswith('Array['): return {'type':'array','items':schema_type(text[6:-1])}
    if text in ['string','integer','number','boolean','object']: return {'type':text}
    return {'$ref':'#/definitions/'+text}

def fetch(page):
    url=f'https://developer.oanda.com/rest-live-v20/{page}-df/'
    with urllib.request.urlopen(url,timeout=60) as response: html=response.read()
    soup=BeautifulSoup(html,'html.parser');definitions={}
    for body in soup.select('div.definition_body'):
        header=body.find_previous_sibling('div',class_='endpoint_header')
        if header is None or header.select_one('span.method') is None: continue
        name=header.select_one('span.method').get_text(strip=True)
        pre=body.find('pre',class_='json_schema')
        if pre:
            props={};required=[]
            for line in pre.get_text().splitlines():
                match=re.match(r'^\s*(\w+)\s*:\s*\(([^,)]+)([^)]*)\)',line)
                if not match: continue
                key,t,options=match.groups();props[key]=schema_type(t)
                if 'required' in options: required.append(key)
            definitions[name]={'type':'object','properties':props}
            if required: definitions[name]['required']=required
        else:
            table=body.find('table')
            if table is None: continue
            heads=[h.get_text(strip=True) for h in table.find_all('th')]
            if heads and heads[0]=='Value':
                values=[row.find('td').get_text(strip=True) for row in table.find_all('tr') if row.find('td')]
                definitions[name]={'type':'string','enum':values}
            else:
                cells=[td.get_text(strip=True) for td in table.find_all(['td','th'])]
                if 'Type' in cells:
                    i=cells.index('Type')
                    if i+1<len(cells) and cells[i+1] in ['string','integer','number','boolean']:
                        definitions[name]={'type':cells[i+1]}
    if not definitions: raise RuntimeError('No definitions parsed: '+url)
    return url,definitions

all_defs={};sources=[]
with concurrent.futures.ThreadPoolExecutor(max_workers=9) as pool:
    for url,definitions in pool.map(fetch,PAGES):
        sources.append(url);all_defs.update(definitions);print(url,len(definitions))
snapshot={'retrieved':datetime.date.today().isoformat(),'sources':sources,'definitions':all_defs}
(ROOT/'spec/documented-definitions.json').write_text(json.dumps(snapshot,indent=2)+'\n',encoding='utf-8')
print('Saved',len(all_defs),'definitions')
