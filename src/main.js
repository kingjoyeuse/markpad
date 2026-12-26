import {DocumentEditor,needsRawPreservation} from './ui/editor.js';
import {isAllowedLinkUri} from './ui/markdown-extensions.js';
import {SpreadsheetView} from './ui/spreadsheet.js';
import {browserPlatform} from './ui/browser-platform.js';
import {createWorkbook,createEvaluator} from './core/workbook.js';
import {createLinkedInsertion,linkedDisplay,rawLinkReplacements,replaceSourceRanges,mapSourceOffset} from './core/linked-cells.js';
import {serializeDocument,parseDocument} from './core/markdown-workbook.js';
import {inspectNumericSelection,formatNumber} from './core/numbers.js';
import {formatBytes} from './core/file-size.js';
import {formatRecentTime} from './ui/recent-time.js';

const $=selector=>document.querySelector(selector);
const WORKER_FORMAT_THRESHOLD=65536;
const VERY_LARGE_FORMATTED_THRESHOLD=500_000;
const GIANT_RAW_THRESHOLD=3_000_000;
const MAX_CALC_HISTORY=50;

let toastTimer;
function notice(message,duration=4500){$('#toast').textContent=message;$('#toast').hidden=false;clearTimeout(toastTimer);toastTimer=setTimeout(()=>$('#toast').hidden=true,duration);}
const native=Boolean(window.markpad);
const platform=window.markpad||browserPlatform(notice);
let editor,sheet,session,workbook=createWorkbook(),savedSource='',dirty=false,checkpointTimer,checkpointMaxTimer,statusTimer,closing=false,saving=false;
let calcShown=false,sheetShown=false,theme='system',calcValue=0,calcFormatted='0',calcValid=true,calcAfterEquals=false,replacing=false;
let calcHistory=[],calcHistoryIndex=-1,calcHistoryDraft='';
const calcVars=Object.create(null);
let checkpointQueue=Promise.resolve(),lastFocus='document',loaded=false,rawChangedSinceSync=false;
let savedBytes=0,sizeTimer,formatWorker=null,formatGeneration=0,formatTimer,formatPending=false,lastEditAt=0,composing=false;
let fastTextBodyOnly=false,insertingLinkedCell=false,lastScrollbarWidth=-1,sidebarPlacementPending=false;
let workbookRevision=0,lastRawWorkbookTail='',lastRawSeparator='',lastWorkbookFallbackNoticeAt=0;
const workbookAppendixCache=new Map();
let documentWarnings=[],giantRawBanner=false,crashedDrafts=[];
const systemTheme=window.matchMedia('(prefers-color-scheme: dark)');

function utf8ByteCount(text){
  const s=String(text??'');
  let bytes=0;
  for(let i=0;i<s.length;i++){
    const code=s.charCodeAt(i);
    if(code<0x80)bytes+=1;
    else if(code<0x800)bytes+=2;
    else if(code>=0xD800&&code<=0xDBFF&&i+1<s.length){
      const next=s.charCodeAt(i+1);
      if(next>=0xDC00&&next<=0xDFFF){bytes+=4;i++;}
      else bytes+=3;
    }else bytes+=3;
  }
  return bytes;
}
function invalidateWorkbookCache(){workbookRevision++;workbookAppendixCache.clear();}
function hasWorkbookContent(wb){
  if(!wb)return false;
  if(wb.linkedCells&&Object.keys(wb.linkedCells).length>0)return true;
  return wb.sheets.some(s=>
    Object.values(s.cells).some(v=>v!=='')||
    s.defaultColumnWidth!==undefined||s.defaultRowHeight!==undefined||
    Object.keys(s.columnWidths||{}).length>0||Object.keys(s.rowHeights||{}).length>0
  );
}
function hasSheetDataOrDimensions(wb){
  if(!wb)return false;
  return wb.sheets.some(s=>
    Object.values(s.cells).some(v=>v!=='')||
    s.defaultColumnWidth!==undefined||s.defaultRowHeight!==undefined||
    Object.keys(s.columnWidths||{}).length>0||Object.keys(s.rowHeights||{}).length>0
  );
}
function serializeWithWorkbook(body,wb=workbook,{forceLF=false}={}){
  const text=String(body??'');
  const cleanText=text.startsWith('\uFEFF')?text.slice(1):text;
  const useCRLF=!forceLF&&Boolean(editor?.useCRLF);
  const sepProbe=
    cleanText===''?'':
    cleanText.endsWith('\r\n\r\n')?'x\r\n\r\n':
    cleanText.endsWith('\n\n')?'x\n\n':
    cleanText.endsWith('\r\n')?'x\r\n':
    cleanText.endsWith('\n')?'x\n':'x';
  const key=`${workbookRevision}:${useCRLF?1:0}:${sepProbe}`;
  let appendix=workbookAppendixCache.get(key);
  if(appendix===undefined){
    const fullProbe=serializeDocument(sepProbe,wb,{useCRLF});
    appendix=fullProbe.slice(sepProbe.length);
    if(useCRLF&&appendix)appendix=appendix.replace(/\r?\n/g,'\r\n');
    workbookAppendixCache.set(key,appendix);
  }
  return appendix?text+appendix:text;
}
function findLastWorkbookStart(text){
  return Math.max(
    text.lastIndexOf('<!-- markpad:workbook:v2:start -->'),
    text.lastIndexOf('<!-- markpad:workbook:v1:start -->'),
  );
}
function rememberRawWorkbookTail(rawText){
  const text=String(rawText??'');
  const idx=findLastWorkbookStart(text);
  if(idx<0||(idx>0&&text.charCodeAt(idx-1)!==10)){lastRawWorkbookTail='';lastRawSeparator='';return;}
  const tail=text.slice(idx);
  if(!/^<!-- markpad:workbook:v([12]):start -->\r?(?:\n|$)/.test(tail)){lastRawWorkbookTail='';lastRawSeparator='';return;}
  lastRawWorkbookTail=tail;
  const prefix=text.slice(0,idx);
  lastRawSeparator=
    prefix.endsWith('\r\n\r\n')?'\r\n\r\n':
    prefix.endsWith('\n\n')?'\n\n':
    prefix.endsWith('\r\n')?'\r\n':
    prefix.endsWith('\n')?'\n':'';
}
function fastSplitRawBody(rawText){
  const text=String(rawText??'');
  const idx=findLastWorkbookStart(text);
  if(idx<0)return lastRawWorkbookTail===''?{unchanged:true,body:text}:{unchanged:false};
  if(idx>0&&text.charCodeAt(idx-1)!==10)return lastRawWorkbookTail===''?{unchanged:true,body:text}:{unchanged:false};
  const tail=text.slice(idx);
  if(tail!==lastRawWorkbookTail)return {unchanged:false};
  const prefix=text.slice(0,idx);
  if(lastRawSeparator&&!prefix.endsWith(lastRawSeparator))return {unchanged:false};
  return {unchanged:true,body:lastRawSeparator?prefix.slice(0,-lastRawSeparator.length):prefix};
}
function pruneOrphanedLinkedCellsLocal(rawBody){
  if(insertingLinkedCell||!editor||!workbook?.linkedCells)return false;
  if(hasSheetDataOrDimensions(workbook))return false;
  const keys=Object.keys(workbook.linkedCells);
  if(!keys.length)return false;
  const liveIds=new Set();
  for(const item of editor.linkedOccurrences(rawBody))liveIds.add(item.id);
  let pruned=false;
  for(const id of keys){
    if(Object.hasOwn(workbook.linkedCells,id)&&!liveIds.has(id)){
      delete workbook.linkedCells[id];
      pruned=true;
    }
  }
  if(pruned){
    if(!Object.keys(workbook.linkedCells).length)delete workbook.linkedCells;
    invalidateWorkbookCache();
  }
  return pruned;
}

function applyTheme(value){theme=['system','dark','light'].includes(value)?value:'system';document.documentElement.dataset.theme=theme==='system'?(systemTheme.matches?'dark':'light'):theme;$('#theme-button').textContent='◐ '+theme[0].toUpperCase()+theme.slice(1);$('#theme-button').title='Theme: '+theme[0].toUpperCase()+theme.slice(1);}
systemTheme.addEventListener('change',()=>{if(theme==='system')applyTheme('system');});
async function chooseTheme(value){await platform.setTheme(value);applyTheme(value);}
function getSource({allowBodyFallback=false}={}){
  if(editor.mode==='raw'){
    if(!fastTextBodyOnly)return editor.getRaw();
    try{return serializeWithWorkbook(editor.getRaw(),workbook);}
    catch(error){
      if(!allowBodyFallback)throw error;
      if(performance.now()-lastWorkbookFallbackNoticeAt>5000){
        lastWorkbookFallbackNoticeAt=performance.now();
        notice('Spreadsheet export limit exceeded; preserving document prose safely. '+error.message,7000);
      }
      return editor.getRaw();
    }
  }
  try{return serializeWithWorkbook(editor.getBody(),workbook);}
  catch(error){
    if(!allowBodyFallback)throw error;
    if(performance.now()-lastWorkbookFallbackNoticeAt>5000){
      lastWorkbookFallbackNoticeAt=performance.now();
      notice('Spreadsheet export limit exceeded; preserving document prose safely. '+error.message,7000);
    }
    return editor.getBody();
  }
}
function refreshTitle(){if(!session)return;$('#document-name').textContent=session.name||'Untitled';$('#web-title').textContent=(dirty?'● ':'')+(session.name||'Untitled');platform.setTitle({name:session.name,dirty}).catch(error=>notice(error.message));}
function status(){clearTimeout(statusTimer);statusTimer=setTimeout(()=>{
  if(!editor)return;
  const hasLink=editor.linkRanges().length>0,linkLabel=hasLink?'Edit link':'Insert link';
  $('[data-format="link"]').setAttribute('aria-label',linkLabel);
  $('[data-format="link"]').title=linkLabel+' (Ctrl+K)';
  $('[data-format="breakLink"]').disabled=!hasLink;
  for(const button of document.querySelectorAll('[data-format]')){
    if(!['link','breakLink','htmlBlock'].includes(button.dataset.format))button.setAttribute('aria-pressed',String(editor.active(button.dataset.format)));
  }
  $('#block-style').value=editor.activeBlock();
},90);}
function isLargeDoc(){
  if(!editor)return false;
  if(editor.mode==='raw')return editor.raw.value.length>WORKER_FORMAT_THRESHOLD;
  return editor.editor.state.doc.content.size>WORKER_FORMAT_THRESHOLD;
}
function isVeryLargeFormatted(){
  return Boolean(editor?.mode==='formatted'&&editor.editor.state.doc.content.size>VERY_LARGE_FORMATTED_THRESHOLD);
}
function sizeStatus({immediate=false}={}){
  clearTimeout(sizeTimer);
  const needsBigSerialize=editor?.mode==='formatted'&&isLargeDoc()&&editor.richChanged&&editor.serializedDoc!==editor.editor.state.doc;
  const delay=immediate?0:(needsBigSerialize?(isVeryLargeFormatted()?1800:750):160);
  sizeTimer=setTimeout(()=>{
    if(!editor)return;
    try{
      const source=getSource(),bytes=utf8ByteCount(source),changed=savedSource===null||source!==savedSource;
      $('#file-size').textContent=session.path?`Size: ${formatBytes(savedBytes)}${changed?' → '+formatBytes(bytes):''}`:`Size: ${formatBytes(bytes)} (unsaved)`;
      $('#file-size').title=`${session.path?'Last saved: '+savedBytes.toLocaleString()+' bytes. ':''}Current UTF-8 save size: ${bytes.toLocaleString()} bytes${changed?' (unsaved changes)':''}. Includes worksheet tables and metadata.`;
    }catch(error){$('#file-size').textContent='Size: unavailable';$('#file-size').title=error.message;}
  },delay);
}
function updateModeLabel(){
  $('#mode-label').textContent=formatPending?'Fast text':editor.mode==='raw'?'Raw':'Formatted';
  $('#mode-icon').textContent=editor.mode==='raw'?'</>':'¶';
  $('#mode-toggle').setAttribute('aria-pressed',String(editor.mode==='raw'));
}
function cancelFormatting(){
  formatGeneration++;clearTimeout(formatTimer);formatWorker?.terminate();formatWorker=null;formatPending=false;
  if(fastTextBodyOnly&&editor?.mode==='raw'){
    fastTextBodyOnly=false;
    if(hasWorkbookContent(workbook)){
      try{
        const start=editor.raw.selectionStart,end=editor.raw.selectionEnd;
        const fullLF=serializeWithWorkbook(editor.raw.value,workbook,{forceLF:true});
        editor.setRaw(fullLF,{preserveFormat:true});
        editor.raw.setSelectionRange(Math.min(start,editor.raw.value.length),Math.min(end,editor.raw.value.length));
        rememberRawWorkbookTail(editor.raw.value);
      }catch(error){notice('Could not expand spreadsheet metadata in Raw mode: '+error.message,6500);}
    }
  }else{
    fastTextBodyOnly=false;
  }
  $('#format-state').hidden=true;updateModeLabel();
}
function queueFormatting(delay=100){
  formatGeneration++;clearTimeout(formatTimer);formatWorker?.terminate();formatWorker=null;
  if(!formatPending)return;
  $('#format-state').hidden=false;$('#format-state').textContent='Formatting…';
  formatTimer=setTimeout(()=>{
    if(!formatPending||composing){if(formatPending)queueFormatting(300);return;}
    const rawSnapshot=editor.getRaw();
    let bodyForWorker,warnings=[];
    if(fastTextBodyOnly){
      bodyForWorker=rawSnapshot;
    }else{
      const parsed=parseDocument(rawSnapshot);
      bodyForWorker=parsed.body;warnings=parsed.warnings;
    }
    const id=formatGeneration;
    if(warnings.length||needsRawPreservation(bodyForWorker)){cancelFormatting();showDocumentWarnings([...warnings,'Raw mode preserves unsupported source exactly.']);return;}
    try{
      const worker=new Worker('format-worker.js');formatWorker=worker;
      worker.onerror=()=>{if(id!==formatGeneration)return;cancelFormatting();notice('Formatting could not complete; the full document remains editable in Raw mode.',6500);};
      worker.onmessage=({data})=>{
        if(id!==formatGeneration||!formatPending||editor.getRaw()!==rawSnapshot)return;
        worker.terminate();formatWorker=null;
        if(data.error){cancelFormatting();notice('Formatting could not complete; the original text is preserved. '+data.error,6500);return;}
        const promote=()=>{
          if(id!==formatGeneration||!formatPending||editor.getRaw()!==rawSnapshot)return;
          if(composing||performance.now()-lastEditAt<350){formatTimer=setTimeout(promote,180);return;}
          try{
            const start=performance.now();
            fastTextBodyOnly=false;
            giantRawBanner=false;
            editor.switchMode('formatted',{body:bodyForWorker,json:data.doc,preserveFocus:true});
            formatPending=false;$('#format-state').hidden=true;updateModeLabel();if(!$('#find-bar').hidden)refreshFind();renderDocumentAlert();status();sizeStatus();scheduleSidebarPlacement();
            window.markpadLoadTiming={...(window.markpadLoadTiming||{}),parseMs:data.parseMs,hydrateMs:performance.now()-start,formattedMs:performance.now()};
          }catch(error){cancelFormatting();notice('Keeping the original text in Raw mode: '+error.message,6500);}
        };requestAnimationFrame(promote);
      };
      worker.postMessage({id,source:bodyForWorker});
    }catch(error){cancelFormatting();notice('Background formatting is unavailable; the document remains editable in Raw mode.',6500);}
  },delay);
}
function beginFormatting(bodySource,{keepSelection=false}={}){
  formatPending=true;fastTextBodyOnly=true;giantRawBanner=false;renderDocumentAlert();
  editor.showFastText(bodySource,{keepSelection});updateModeLabel();queueFormatting();
}
function editChanged(){syncDocumentCellEdits();lastEditAt=performance.now();if(formatPending)queueFormatting(500);sizeStatus();if(!isLargeDoc()||lastScrollbarWidth<=0)scheduleSidebarPlacement();if(!loaded)return;dirty=true;refreshTitle();$('#document-state').textContent='Saving draft…';const veryLarge=isVeryLargeFormatted();clearTimeout(checkpointTimer);checkpointTimer=setTimeout(()=>checkpoint().catch(reportCheckpointFailure),veryLarge?900:350);if(!checkpointMaxTimer)checkpointMaxTimer=setTimeout(()=>checkpoint().catch(reportCheckpointFailure),veryLarge?6000:2000);status();}
function reportCheckpointFailure(error){$('#document-state').textContent='Draft not backed up';notice('Could not preserve this draft: '+error.message,9000);}
// A link is an ordinary editable Markdown label; the workbook owns its target.
// Only explicit registered IDs synchronize. No regex replacement of arbitrary
// matching numbers is used, and calculator inserts remain ordinary text.
let syncingLinks=false;
function refreshCellLinks(preserveIds=new Set()){
  const links=workbook.linkedCells;if(!links||!editor)return;
  const evaluate=createEvaluator(workbook);
  if(editor.mode==='raw'){
    const rawVal=editor.raw.value;
    let body;
    if(fastTextBodyOnly){
      body=rawVal;
    }else{
      const fast=fastSplitRawBody(rawVal);
      if(fast.unchanged)body=fast.body;
      else{const parsed=parseDocument(rawVal);if(parsed.warnings.length)return;body=parsed.body;}
    }
    const replacements=rawLinkReplacements(body,workbook).filter(patch=>!preserveIds.has(patch.id));
    const start=editor.raw.selectionStart,end=editor.raw.selectionEnd,scroll=editor.raw.scrollTop;
    const nextBody=replaceSourceRanges(body,replacements);
    for(const [id,link] of Object.entries(links))if(Object.hasOwn(links,id)&&!preserveIds.has(id))link.lastText=linkedDisplay(workbook,link,evaluate);
    invalidateWorkbookCache();
    const nextRaw=fastTextBodyOnly?nextBody:serializeWithWorkbook(nextBody,workbook,{forceLF:true});
    editor.setRaw(nextRaw,{preserveFormat:true});
    if(!fastTextBodyOnly)rememberRawWorkbookTail(editor.raw.value);
    editor.raw.setSelectionRange(mapSourceOffset(start,replacements),mapSourceOffset(end,replacements));editor.raw.scrollTop=scroll;
    rawChangedSinceSync=false;
  }else{
    editor.refreshLinkedValues(workbook,preserveIds);
    for(const [id,link] of Object.entries(links))if(Object.hasOwn(links,id)&&!preserveIds.has(id))link.lastText=linkedDisplay(workbook,link,evaluate);
    invalidateWorkbookCache();
  }
}
function syncDocumentCellEdits(){
  if(syncingLinks||!editor||!sheet||!workbook.linkedCells||editor.editor.view.composing)return;
  syncingLinks=true;
  try{
    let source;
    if(editor.mode==='raw'){
      const rawVal=editor.raw.value;
      if(fastTextBodyOnly){
        source=rawVal;
      }else{
        const fast=fastSplitRawBody(rawVal);
        if(fast.unchanged){
          source=fast.body;
        }else{
          const parsed=parseDocument(rawVal);if(parsed.warnings.length)return;
          source=parsed.body;
          // If metadata itself was deliberately edited, use the same conservative
          // import path as mode switching before considering link-label changes.
          if(JSON.stringify(parsed.workbook)!==JSON.stringify(workbook)){
            workbook=parsed.workbook;sheet.setWorkbook(workbook);workbook=sheet.workbook;
            invalidateWorkbookCache();
          }
          rememberRawWorkbookTail(rawVal);
        }
      }
    }
    const links=workbook.linkedCells;
    const pending=new Map(),preserve=new Set();
    for(const item of editor.linkedOccurrences(source)){
      if(!Object.hasOwn(links,item.id))continue;
      const link=links[item.id];
      if(!link||link.address===null||!workbook.sheets.some(s=>s.id===link.sheetId)||item.text===link.lastText)continue;
      pending.set(link.sheetId+'!'+link.address,{sheetId:link.sheetId,address:link.address,after:item.text});
      preserve.add(item.id);link.lastText=item.text;
    }
    if(pending.size){
      invalidateWorkbookCache();
      sheet.applyCells([...pending.values()]);workbook=sheet.workbook;
      invalidateWorkbookCache();
      refreshCellLinks(preserve);
    }else{
      pruneOrphanedLinkedCellsLocal(source);
    }
  }catch(error){notice('Cell link could not be updated: '+error.message);}
  finally{syncingLinks=false;}
}
function worksheetChanged(next){
  workbook=next;invalidateWorkbookCache();
  if(syncingLinks)return;
  syncingLinks=true;
  try{
    if(workbook.linkedCells)refreshCellLinks();
    else if(editor.mode==='raw'&&!fastTextBodyOnly){
      const selection=editor.selection();
      const fast=fastSplitRawBody(editor.raw.value);
      const body=fast.unchanged?fast.body:parseDocument(editor.raw.value).body;
      editor.setRaw(serializeWithWorkbook(body,workbook,{forceLF:true}),{history:true,preserveFormat:true});
      rememberRawWorkbookTail(editor.raw.value);
      editor.raw.setSelectionRange(Math.min(selection.from,editor.raw.value.length),Math.min(selection.to,editor.raw.value.length));rawChangedSinceSync=false;
    }
  }catch(error){notice(error.message,6500);}
  finally{syncingLinks=false;}
  editChanged();
}

function parseCurrentSource(source){
  const parsed=parseDocument(source);
  // Empty worksheets are session UI state until they contain data. Switching
  // editor mode must not reset their names or the selected cell.
  if(parsed.body===source&&!parsed.warnings.length&&workbook.sheets.every(s=>!Object.keys(s.cells).length))parsed.workbook=workbook;
  return parsed;
}
function syncRawWorkbook(){
  if(editor.mode!=='raw'||!rawChangedSinceSync||fastTextBodyOnly)return true;
  const rawVal=editor.raw.value;
  const fast=fastSplitRawBody(rawVal);
  if(fast.unchanged){rawChangedSinceSync=false;return true;}
  const parsed=parseCurrentSource(editor.getRaw());showDocumentWarnings(parsed.warnings);
  if(parsed.warnings.length){notice('The raw spreadsheet section has changed. Restore its marked section before editing the sidebar, or keep working in raw mode.',6500);return false;}
  if(JSON.stringify(parsed.workbook)!==JSON.stringify(workbook)){workbook=parsed.workbook;sheet.setWorkbook(workbook);workbook=sheet.workbook;invalidateWorkbookCache();}
  rememberRawWorkbookTail(rawVal);
  rawChangedSinceSync=false;return true;
}
function renderDocumentAlert(){
  const panel=$('#document-alert');
  if(!panel)return;
  const hasWarnings=documentWarnings.length>0;
  const hasDrafts=crashedDrafts.length>0;
  if(!hasWarnings&&!giantRawBanner&&!hasDrafts){panel.replaceChildren();panel.hidden=true;return;}
  const frag=document.createDocumentFragment();
  if(hasWarnings){
    const row=document.createElement('div');row.className='alert-row';
    const text=document.createElement('span');text.textContent=documentWarnings.join(' ');
    row.append(text);frag.append(row);
  }
  if(giantRawBanner){
    const row=document.createElement('div');row.className='alert-row';
    const text=document.createElement('span');text.textContent='Large file opened in Fast Raw mode.';
    const btn=document.createElement('button');btn.type='button';btn.className='alert-action primary';btn.textContent='Format document (Ctrl+Tab)';
    btn.onclick=()=>toggleMode();
    row.append(text,btn);frag.append(row);
  }
  if(hasDrafts){
    const row=document.createElement('div');row.className='alert-row';
    const text=document.createElement('span');
    const actions=document.createElement('span');actions.className='alert-actions';
    if(crashedDrafts.length===1){
      const draft=crashedDrafts[0];
      const title=draft.title||draft.name||'Untitled';
      text.textContent=`Unclosed draft found from a previous session: “${title}”.`;
      const restore=document.createElement('button');restore.type='button';restore.className='alert-action primary';restore.textContent='Restore draft';
      restore.onclick=()=>{crashedDrafts=[];renderDocumentAlert();Promise.resolve(platform.openRecent(draft.id)).catch(error=>notice(error.message));};
      const recents=document.createElement('button');recents.type='button';recents.className='alert-action';recents.textContent='Recent files & drafts';
      recents.onclick=()=>showRecents();
      actions.append(restore,recents);
    }else{
      text.textContent=`${crashedDrafts.length} unclosed drafts were found from a previous session.`;
      const review=document.createElement('button');review.type='button';review.className='alert-action primary';review.textContent='Review drafts';
      review.onclick=()=>showRecents();
      actions.append(review);
    }
    const dismiss=document.createElement('button');dismiss.type='button';dismiss.className='alert-action';dismiss.textContent='Dismiss';
    dismiss.onclick=()=>{crashedDrafts=[];renderDocumentAlert();};
    actions.append(dismiss);
    row.append(text,actions);frag.append(row);
  }
  panel.replaceChildren(frag);
  panel.hidden=false;
}
function showDocumentWarnings(warnings){documentWarnings=(warnings||[]).filter(Boolean);renderDocumentAlert();}
async function checkpoint(){
  clearTimeout(checkpointTimer);clearTimeout(checkpointMaxTimer);checkpointMaxTimer=null;
  let markdown;
  try{markdown=getSource({allowBodyFallback:true});}
  catch(error){markdown=editor.mode==='raw'?editor.getRaw():editor.getBody();reportCheckpointFailure(error);}
  dirty=savedSource===null||markdown!==savedSource;refreshTitle();
  const payload={markdown,dirty,name:session.name,mode:editor.mode};
  const operation=checkpointQueue.catch(()=>{}).then(()=>platform.checkpoint(payload));
  checkpointQueue=operation;
  return operation.then(result=>{$('#document-state').textContent=dirty?'Draft preserved':session.path?'Saved':'New note';return result;});
}
async function save(saveAs=false){
  if(saving||replacing)return;saving=true;
  try{
    sheet.commitEditing();const markdown=getSource();const result=await platform.save({markdown,saveAs});
    if(result?.canceled)return;if(!result?.saved)throw new Error('The save operation did not complete.');
    session.name=result.name||session.name;session.path=result.path||session.path;savedSource=markdown;savedBytes=utf8ByteCount(markdown);sizeStatus({immediate:true});
    dirty=getSource({allowBodyFallback:true})!==savedSource;refreshTitle();await checkpoint();notice('Saved '+session.name,2200);
  }catch(error){notice('Could not save: '+error.message,9000);}finally{saving=false;}
}
function toggleMode(){
  try{
    sheet.commitEditing();
    if(formatPending){cancelFormatting();return;}
    if(editor.mode==='formatted'){
      const fullSource=getSource({allowBodyFallback:true});
      editor.switchMode('raw',{fullSource});
      rememberRawWorkbookTail(editor.raw.value);
      rawChangedSinceSync=false;giantRawBanner=false;showDocumentWarnings([]);
    }else{
      const source=editor.getRaw(),parsed=parseCurrentSource(source);
      if(parsed.warnings.length||needsRawPreservation(parsed.body)){showDocumentWarnings([...parsed.warnings,'Raw mode preserves extended source such as front matter or an edited spreadsheet section.']);notice('Keeping raw mode to preserve this document’s source.');return;}
      if(JSON.stringify(workbook)!==JSON.stringify(parsed.workbook)){workbook=parsed.workbook;sheet.setWorkbook(workbook);workbook=sheet.workbook;invalidateWorkbookCache();}
      rawChangedSinceSync=false;
      if(parsed.body.length>WORKER_FORMAT_THRESHOLD){beginFormatting(parsed.body,{keepSelection:true});return;}
      giantRawBanner=false;editor.switchMode('formatted',{body:parsed.body});showDocumentWarnings(parsed.warnings);
    }
    updateModeLabel();if(!$('#find-bar').hidden)refreshFind();else editor.setFindHighlight([],-1);scheduleSidebarPlacement();checkpoint().catch(reportCheckpointFailure);status();
  }catch(error){
    notice('Could not switch mode: '+error.message,6500);
  }
}
function updateSidebarPlacement(){
  sidebarPlacementPending=false;
  if(!editor)return;
  const surface=editor.mode==='raw'?editor.raw:editor.richElement;
  const showingScrollbar=surface.scrollHeight>surface.clientHeight+1;
  const width=showingScrollbar?Math.max(0,surface.offsetWidth-surface.clientWidth):0;
  if(width===lastScrollbarWidth)return;
  lastScrollbarWidth=width;
  document.documentElement.style.setProperty('--editor-scrollbar-width',`${width}px`);
}
function scheduleSidebarPlacement(){
  if(sidebarPlacementPending)return;
  sidebarPlacementPending=true;
  requestAnimationFrame(updateSidebarPlacement);
}
function setPane(which,shown){
  if(which==='calculator')calcShown=shown;else{if(shown&&!syncRawWorkbook())return false;if(!shown)sheet.commitEditing();sheetShown=shown;}
  $('#calculator').hidden=!calcShown;$('#spreadsheet').hidden=!sheetShown;$('#calc-reserve').hidden=calcShown||!sheetShown;
  $('#sidebar').hidden=!(calcShown||sheetShown);$('#sidebar-resizer').hidden=!(calcShown||sheetShown);
  $('#workspace').dataset.panels=calcShown?(sheetShown?'both':'calculator'):(sheetShown?'spreadsheet':'none');
  $('#calc-tab').setAttribute('aria-expanded',String(calcShown));$('#sheet-tab').setAttribute('aria-expanded',String(sheetShown));
  platform.setPanes?.({calculator:calcShown,spreadsheet:sheetShown}).catch(error=>notice(error.message));
  requestAnimationFrame(()=>{updateSidebarPlacement();if(sheetShown)sheet.refresh();});return true;
}
// Single calculator evaluation adapter (swapped to evaluateCalculatorExpression
// from phase3-core after merge for unit conversions and named variables).
function evalCalcInput(expr,vars){
  const result=inspectNumericSelection(expr);
  return {...result,formatted:result.valid?formatNumber(result.value):'',unit:null,assigned:null};
}
function pushCalcHistory(expression){
  const entry=String(expression??'').trim();
  if(!entry)return;
  if(calcHistory.at(-1)!==entry){
    calcHistory.push(entry);
    if(calcHistory.length>MAX_CALC_HISTORY)calcHistory.shift();
  }
  calcHistoryIndex=-1;
  calcHistoryDraft='';
}
function recallCalcHistory(direction,input){
  if(!calcHistory.length)return false;
  if(direction<0){
    if(calcHistoryIndex===-1){calcHistoryDraft=input.value;calcHistoryIndex=calcHistory.length-1;}
    else if(calcHistoryIndex>0)calcHistoryIndex--;
  }else{
    if(calcHistoryIndex===-1)return false;
    if(calcHistoryIndex<calcHistory.length-1)calcHistoryIndex++;
    else{
      calcHistoryIndex=-1;
      const draft=calcHistoryDraft;
      calcAfterEquals=false;
      updateCalculator(draft);
      input.setSelectionRange(draft.length,draft.length);
      return true;
    }
  }
  const entry=calcHistory[calcHistoryIndex];
  calcAfterEquals=false;
  updateCalculator(entry);
  input.setSelectionRange(entry.length,entry.length);
  return true;
}
function insertCalcVariable(name){
  const input=$('#calc-expression');
  if(!input)return;
  let value=input.value,start=input.selectionStart??value.length,end=input.selectionEnd??value.length;
  if(calcAfterEquals){value='';start=0;end=0;}
  const next=value.slice(0,start)+name+value.slice(end);
  const caret=start+name.length;
  calcAfterEquals=false;calcHistoryIndex=-1;
  updateCalculator(next);
  input.focus({preventScroll:true});
  input.setSelectionRange(caret,caret);
}
function renderCalcVars(){
  const strip=$('#calc-vars');
  if(!strip)return;
  const keys=Object.keys(calcVars);
  if(!keys.length){strip.replaceChildren();strip.hidden=true;return;}
  const ordered=keys.includes('ans')?['ans',...keys.filter(k=>k!=='ans')]:keys;
  const frag=document.createDocumentFragment();
  for(const name of ordered){
    const chip=document.createElement('button');
    chip.type='button';chip.className='calc-var-chip';
    const val=formatNumber(calcVars[name]);
    chip.textContent=`${name} = ${val}`;
    chip.title=`Insert variable ${name} (${val})`;
    chip.onmousedown=event=>event.preventDefault();
    chip.onclick=()=>insertCalcVariable(name);
    frag.append(chip);
  }
  strip.replaceChildren(frag);
  strip.hidden=false;
}
async function copyCalcResult(){
  if(!calcValid)return;
  const text=$('#calc-result')?.textContent?.trim();
  if(!text)return;
  try{
    await(platform.writeClipboard?platform.writeClipboard(text):navigator.clipboard.writeText(text));
    notice(`Copied ${text}`,1600);
  }catch(error){notice('Could not copy result: '+error.message);}
}
function updateCalculator(expression,{equal=false}={}){
  const trimmed=String(expression??'').trim();
  $('#calc-expression').value=expression;
  const result=evalCalcInput(trimmed||'0',calcVars);
  calcValid=Boolean(result.valid);
  $('#calc-error').textContent=result.valid?'':result.error||'Enter a valid number or expression.';
  $('#calc-insert').disabled=!result.valid;
  if(result.valid){
    calcValue=result.value;
    calcFormatted=result.formatted||formatNumber(result.value);
    $('#calc-result').textContent=calcFormatted;
    if(equal){
      calcAfterEquals=true;
      if(trimmed){
        pushCalcHistory(trimmed);
        calcVars.ans=result.value;
        if(result.assigned?.name)calcVars[result.assigned.name]=result.assigned.value;
        renderCalcVars();
      }
    }
  }
  return result;
}
function sendToCalculator(){const sel=editor.selection();const result=evalCalcInput(sel.text,calcVars);if(!result.valid){notice('Select a number or a valid numeric equation first.');return;}updateCalculator(sel.text);setPane('calculator',true);const input=$('#calc-expression');input.focus({preventScroll:true});input.setSelectionRange(input.value.length,input.value.length);}
function insertCalculator(){if(!calcValid){notice('Finish the calculator expression before inserting its result.');return;}editor.insertText(calcFormatted||formatNumber(calcValue));setPane('calculator',true);}
function evaluateInline(){const sel=editor.selection();const result=inspectNumericSelection(sel.text);if(!result.valid||!result.isEquation){notice('Select a numeric equation to append its result.');return;}editor.insertText(' = '+(result.formatted||formatNumber(result.value)),{append:true});}
function sendToSpreadsheet(){const sel=editor.selection();if(!sel.text){notice('Select text or an equation to send to the active cell.');return;}if(!setPane('spreadsheet',true))return;sheet.receiveText(sel.text);sheet.focus();}
function insertSpreadsheet(){
  if(!syncRawWorkbook()||!sheet.commitEditing())return;
  insertingLinkedCell=true;
  try{
    const {rows,cols}=sheet.selectedMatrix();const spec=createLinkedInsertion(workbook,sheet.activeSheetId,rows,cols);
    const nextLinks=Object.create(null);
    if(workbook.linkedCells)for(const k of Object.keys(workbook.linkedCells))if(Object.hasOwn(workbook.linkedCells,k))nextLinks[k]=workbook.linkedCells[k];
    for(const k of Object.keys(spec.links))if(Object.hasOwn(spec.links,k))nextLinks[k]=spec.links[k];
    workbook.linkedCells=nextLinks;sheet.workbook=workbook;invalidateWorkbookCache();
    if(editor.mode==='raw'){
      // Insert the linked-cell Markdown into `body` FIRST, then serialize with
      // the workbook so the link can never be glued onto `<!-- markpad:workbook...`.
      const selection=editor.selection();
      const rawVal=editor.raw.value;
      const body=fastTextBodyOnly?rawVal:(fastSplitRawBody(rawVal).unchanged?fastSplitRawBody(rawVal).body:parseDocument(rawVal).body);
      const from=Math.min(selection.from,body.length),to=Math.min(selection.to,body.length);
      const inserted=spec.table?'\n\n'+spec.markdown+'\n\n':spec.markdown;
      const nextBody=body.slice(0,from)+inserted+body.slice(to);
      const cursor=from+inserted.length;
      const nextRaw=fastTextBodyOnly?nextBody:serializeWithWorkbook(nextBody,workbook,{forceLF:true});
      editor.setRaw(nextRaw,{history:true,preserveFormat:true});
      if(!fastTextBodyOnly)rememberRawWorkbookTail(editor.raw.value);
      editor.raw.setSelectionRange(cursor,cursor);
      editor.raw.focus();
      rawChangedSinceSync=false;
    }else{
      editor.insertLinkedCells(spec);
    }
    setPane('spreadsheet',true);editChanged();
  }catch(error){notice(error.message);}
  finally{insertingLinkedCell=false;}
}

async function clipboardEdit(action){
  const selection=editor.selection(),mode=editor.mode,source=getSource({allowBodyFallback:true});
  let text='';
  if(action==='cut'){if(platform.writeClipboard)await platform.writeClipboard(selection.text);else await navigator.clipboard.writeText(selection.text);}
  else text=await(platform.readClipboard?platform.readClipboard():navigator.clipboard.readText());
  if(editor.mode!==mode||getSource({allowBodyFallback:true})!==source){notice('The document changed while the clipboard was working. Please try again.');return;}
  editor.selectRange(selection.from,selection.to);editor.insertText(text);
}
function openPopup(items,x,y){
  const popup=$('#popup-menu');popup.replaceChildren();
  for(const item of items){if(item.separator){popup.append(document.createElement('hr'));continue;}const button=document.createElement('button');button.type='button';button.setAttribute('role','menuitem');button.disabled=Boolean(item.disabled);const label=document.createElement('span');label.textContent=item.label;button.append(label);if(item.shortcut){const key=document.createElement('kbd');key.textContent=item.shortcut;button.append(key);}button.addEventListener('mousedown',event=>event.preventDefault());button.addEventListener('click',()=>{closePopup();Promise.resolve().then(item.action).catch(error=>notice(error.message));});popup.append(button);}
  popup.hidden=false;popup.style.left=Math.min(x,innerWidth-popup.offsetWidth-6)+'px';popup.style.top=Math.min(y,innerHeight-popup.offsetHeight-6)+'px';
}
function closePopup(){$('#popup-menu').hidden=true;}
document.addEventListener('pointerdown',event=>{if(!event.target.closest('#popup-menu,[data-menu],#theme-button'))closePopup();});
document.addEventListener('keydown',event=>{if(event.key==='Escape')closePopup();});
function themeMenu(event){const rect=event.currentTarget.getBoundingClientRect();openPopup(['system','light','dark'].map(value=>({label:(theme===value?'✓ ':'')+value[0].toUpperCase()+value.slice(1)+(value==='system'?' (default)':''),action:()=>chooseTheme(value)})),rect.left,rect.top-115);}

function modal(title,buildBody,actions=[]){
  const dialog=$('#modal'),container=$('#modal-content');container.replaceChildren();const header=document.createElement('div');header.className='modal-header';const heading=document.createElement('h2');heading.textContent=title;const close=document.createElement('button');close.textContent='×';close.ariaLabel='Close dialog';close.onclick=()=>dialog.close();header.append(heading,close);const body=document.createElement('div');body.className='modal-body';buildBody(body);container.append(header,body);
  if(actions.length){const footer=document.createElement('div');footer.className='modal-footer';for(const action of actions){const button=document.createElement('button');button.textContent=action.label;if(action.primary)button.className='primary';button.onclick=()=>action.run(dialog);footer.append(button);}container.append(footer);}
  if(!dialog.open)dialog.showModal();return dialog;
}
function confirmAction(title,message,action){modal(title,body=>{body.textContent=message;},[{label:'Cancel',run:dialog=>dialog.close()},{label:'Forget draft',primary:true,run:async dialog=>{try{await action();dialog.close();showRecents();}catch(error){notice(error.message);}}}]);}
function linkDialog(){
  const selection=editor.selection();
  const range=editor.linkRanges()[0];
  if(range&&selection.from===selection.to){
    selection.from=range.from;
    selection.to=range.to;
    selection.text=editor.editor.state.doc.textBetween(range.from,range.to);
  }
  const current=range?.mark.attrs.href||'';
  let addressInput,textInput;
  modal(range?'Edit link':'Insert link',body=>{
    const textLabel=document.createElement('label');textLabel.textContent='Link text';
    textInput=document.createElement('input');textInput.value=selection.text;textInput.placeholder='Text to display';textInput.setAttribute('aria-label','Link text');textLabel.append(textInput);
    textInput.readOnly=selection.text.includes('\n');
    const addressLabel=document.createElement('label');addressLabel.textContent='Link address';
    addressInput=document.createElement('input');addressInput.value=current;addressInput.placeholder='https://example.com or docs/file.md';addressInput.type='text';addressInput.setAttribute('aria-label','Link address');addressLabel.append(addressInput);
    body.append(textLabel,addressLabel);const note=document.createElement('p');note.className='help-note';note.textContent='Use https://, http://, mailto:, a relative file path (docs/file.md), or a document anchor (#heading). Blank link text uses the address.';body.append(note);
  },[{label:'Cancel',run:dialog=>dialog.close()},{label:'Apply',primary:true,run:dialog=>{
    const value=addressInput.value.trim();
    if(value&&!isAllowedLinkUri(value)){notice('Use a web address, mailto: link, relative path, or #anchor.');addressInput.focus();return;}
    const label=textInput.value||value;dialog.close();
    editor.applyLink(selection,value,textInput.readOnly?selection.text:label);
  }}]);(selection.text?addressInput:textInput).focus();
}
async function showRecents(){
  const entries=await platform.listRecents();
  modal('Recent files & drafts',body=>{
    const intro=document.createElement('p');intro.className='help-note';
    intro.textContent='Closing a window keeps its draft here. Saved files are only changed when you choose Save.';
    body.append(intro);
    if(!entries.length){
      const empty=document.createElement('p');empty.className='empty-recents';
      empty.textContent='Your recent notes will appear here.';body.append(empty);
    }
    for(const entry of entries){
      const row=document.createElement('div');row.className='recent-row';
      const button=document.createElement('button');button.className='recent-main';
      const header=document.createElement('span');header.className='recent-main-header';
      const name=document.createElement('strong');name.textContent=(entry.dirty||!entry.path?'● ':'')+entry.name;
      const time=document.createElement('span');time.className='recent-time';
      time.textContent=formatRecentTime(entry.updatedAt);time.title=new Date(entry.updatedAt).toLocaleString();
      header.append(name,time);
      const detail=document.createElement('span');detail.textContent=entry.path||'Unsaved draft';
      const excerpt=document.createElement('span');excerpt.textContent=entry.excerpt||'';
      button.append(header,detail,excerpt);
      button.onclick=async()=>{await platform.openRecent(entry.id);$('#modal').close();};
      const forget=document.createElement('button');forget.className='recent-remove';
      forget.textContent='Forget';forget.title='Remove recovery copy; keep saved file';
      forget.disabled=entry.id===session.id;
      forget.onclick=()=>native?platform.removeRecent(entry.id).then(showRecents).catch(error=>notice(error.message)):confirmAction(
        'Forget this draft?','This removes the recoverable copy of “'+entry.name+'”. Its saved file, if any, stays on disk. Unsaved edits in this draft will be lost.',()=>platform.removeRecent(entry.id));
      row.append(button,forget);body.append(row);
    }
  });
}
function help(){modal('Markpad · tables-links-logo-2026-11-09',body=>{
  const headings=[['Editor',[['Ctrl+Tab','Switch formatted / raw'],['Ctrl+N','New Markpad in this window'],['Ctrl+Shift+N','New Markpad Window'],['Ctrl+O','Open file'],['Ctrl+S / Ctrl+Shift+S','Save / Save As'],['Ctrl+B / I / U / K','Bold / Italic / Underline / Link'],['Ctrl+E / Ctrl+Shift+C','Inline code / Code block'],['Ctrl+Shift+7 / 8 / 9','Numbered list / Bulleted list / Quote'],['Ctrl+Alt+1 / 2 / 3','Heading 1 / 2 / 3'],['Ctrl+Shift+X','Strikethrough'],['Ctrl+mouse wheel','Zoom in / out'],['Ctrl+F / H','Find / Replace (toggle Aa case, W whole word, .* regex; Esc closes)']]],['Calculator · Alt+Shift',[['Alt+Shift+Right','Send selected number or equation to calculator'],['Alt+Shift+Left / keypad Enter','Insert calculator result in document'],['Alt+Shift+Up / Down','Show / Hide calculator'],['Up / Down in expression','Recall previous calculations from this session'],['name = expr / ans','Store temporary variables and reuse the last result'],['100 km to mi','Convert units (length, mass, temperature, data, time, area, volume)']]],['Spreadsheet · Alt+Ctrl',[['Alt+Ctrl+Right','Send selection to active cell'],['Alt+Ctrl+Left / keypad Enter','Insert selected cells as linked text / a linked table'],['Alt+Ctrl+Up / Down','Show / Hide spreadsheet'],['F2 / Escape','Edit cell / Cancel edit'],['Ctrl+D / R','Fill down / right'],['Ctrl+V','Paste tab- or comma-separated tables (TSV / CSV)'],['Ctrl+PageUp / PageDown','Switch worksheet'],['Ctrl / Shift + header click','Toggle individual / select consecutive rows or columns'],['Double-click a header edge','Auto-fit that row/column or the selected headers'],['Drag left of A / above 1','Set all column widths / all row heights']]],['Inline calculation',[['Alt+Ctrl+Shift+Right','Append “ = result” after selected equation']]]];
  for(const [title,rows] of headings){const h=document.createElement('h3');h.textContent=title;const table=document.createElement('table');for(const [key,action] of rows){const row=table.insertRow();const cell=row.insertCell();const k=document.createElement('kbd');k.textContent=key;cell.append(k);row.insertCell().textContent=action;}body.append(h,table);}
  const p=document.createElement('p');p.className='help-note';p.textContent='Use the Alt modifier with every calculator or spreadsheet transfer. The Enter shortcuts use the numeric keypad. Calculator history and variables stay temporary and are never saved to your file. Worksheets save as readable Markdown tables, with hidden formula metadata. Percent is arithmetic: 10% = 0.1. Currency symbols are ignored; amounts are not converted.';body.append(p);
});}

let matches=[],matchIndex=-1;
let findOptions={caseSensitive:false,wholeWord:false,regex:false};
function sameMatches(a,b){
  if(a===b)return true;
  if(!a||!b||a.length!==b.length||a.error!==b.error)return false;
  for(let i=0;i<a.length;i++)if(a[i].from!==b[i].from||a[i].to!==b[i].to)return false;
  return true;
}
function findOpen(replace=false){
  const fromFindBar=Boolean(document.activeElement?.closest('#find-bar'));
  if(!fromFindBar){
    const sel=editor.selection();
    if(sel.text&&!/[\r\n]/.test(sel.text)&&sel.text.length<=200){
      $('#find-input').value=sel.text;
    }
  }
  $('#find-bar').hidden=false;$('#replace-input').hidden=!replace;$('#replace-one').hidden=!replace;$('#replace-all').hidden=!replace;
  $('#find-input').focus();$('#find-input').select();refreshFind();
}
function closeFind(){
  if($('#find-bar').hidden)return;
  $('#find-bar').hidden=true;matches=[];matchIndex=-1;
  editor.setFindHighlight([],-1);
  editor.focus();
}
function toggleFindOption(key,button){
  findOptions[key]=!findOptions[key];
  button.setAttribute('aria-pressed',String(findOptions[key]));
  refreshFind();
}
function formatFindCount(count,index=-1){
  const suffix=count>=10000?'+':'';
  return index>=0?`${index+1} / ${count}${suffix}`:`${count}${suffix} found`;
}
function refreshFind(){
  const query=$('#find-input').value;
  matches=editor.findMatches(query,findOptions);matchIndex=-1;
  const countEl=$('#find-count');
  if(matches.error){
    countEl.textContent=matches.error;countEl.classList.add('error-note');
    editor.setFindHighlight([],-1);return;
  }
  countEl.classList.remove('error-note');
  if(!query){countEl.textContent='';editor.setFindHighlight([],-1);return;}
  countEl.textContent=formatFindCount(matches.length);
  editor.setFindHighlight(matches,-1);
}
function refreshFindIfNeeded(){
  const query=$('#find-input').value;
  const next=editor.findMatches(query,findOptions);
  if(!sameMatches(next,matches)){
    matches=next;matchIndex=-1;
    const countEl=$('#find-count');
    if(matches.error){countEl.textContent=matches.error;countEl.classList.add('error-note');editor.setFindHighlight([],-1);}
    else{countEl.classList.remove('error-note');countEl.textContent=query?formatFindCount(matches.length):'';editor.setFindHighlight(query?matches:[],-1);}
  }
}
function selectMatchAt(index,{focus=false}={}){
  if(matches.error||!matches.length)return;
  matchIndex=((index%matches.length)+matches.length)%matches.length;
  const m=matches[matchIndex];
  editor.setFindHighlight(matches,matchIndex);
  editor.selectRange(m.from,m.to,{focus,scrollSmooth:true});
  $('#find-count').textContent=formatFindCount(matches.length,matchIndex);
}
function findNext(direction=1,{focus=false}={}){
  refreshFindIfNeeded();
  if(matches.error||!matches.length)return;
  const nextIndex=matchIndex<0?(direction>=0?0:matches.length-1):matchIndex+direction;
  selectMatchAt(nextIndex,{focus});
}
function replaceOne(){
  refreshFindIfNeeded();
  if(matches.error||!matches.length)return;
  if(matchIndex<0){selectMatchAt(0);return;}
  const current=matches[matchIndex];
  if(!current)return;
  const wasInReplace=document.activeElement===$('#replace-input');
  const replacement=$('#replace-input').value;
  const afterPos=current.from+replacement.length;
  editor.selectRange(current.from,current.to,{focus:false});
  editor.insertText(replacement);
  refreshFind();
  if(matches.length&&!matches.error){
    const nextIdx=matches.findIndex(m=>m.from>=afterPos);
    selectMatchAt(nextIdx>=0?nextIdx:0);
  }
  if(wasInReplace)$('#replace-input').focus();
}
function replaceAll(){
  refreshFindIfNeeded();
  if(matches.error||!matches.length)return;
  const wasInReplace=document.activeElement===$('#replace-input');
  editor.replaceMatches(matches,$('#replace-input').value);
  refreshFind();
  if(wasInReplace)$('#replace-input').focus();
}
function focusIsSheet(){return lastFocus==='spreadsheet';}
async function command(action){
  if(action==='new-document'){
    if(replacing||closing||saving||!sheet.commitEditing())return;
    replacing=true;
    $('#app').inert=true;
    try{await checkpoint();await platform.newDocument();}
    catch(error){notice('Could not start a new Markpad: '+error.message,9000);}
    finally{$('#app').inert=false;replacing=false;editor.focus();}
    return;
  }
  if(replacing&&action!=='prepare-close')return;
  if(action==='save')return save();if(action==='save-as')return save(true);if(action==='toggle-mode')return toggleMode();
  if(action==='open'){sheet.commitEditing();await checkpoint();return platform.open();}
  if(action==='calculator-toggle')return setPane('calculator',!calcShown);
  if(action==='spreadsheet-toggle')return setPane('spreadsheet',!sheetShown);
  if(action==='send-to-calculator')return sendToCalculator();if(action==='insert-calculator')return insertCalculator();if(action==='evaluate-inline')return evaluateInline();
  if(action==='send-to-spreadsheet')return sendToSpreadsheet();if(action==='insert-spreadsheet')return insertSpreadsheet();
  if(action==='recent')return showRecents();if(action==='help')return help();if(action==='find')return findOpen();if(action==='replace')return findOpen(true);
  if(action==='undo'||action==='redo'){
    const active=document.activeElement;
    if(active?.matches('input,textarea')&&active!==editor.raw){document.execCommand(action);return;}
    return focusIsSheet()?sheet[action]():editor[action]();
  }
  if(action==='prepare-close'){
    if(closing)return;closing=true;
    $('#app').inert=true;
    if(document.activeElement instanceof HTMLElement)document.activeElement.blur();
    try{
      try{sheet.commitEditing();}catch(error){notice(error.message,6000);}
      $('#document-state').textContent='Preserving draft…';
      await checkpoint();
      await platform.readyToClose();
    }catch(error){
      $('#app').inert=false;
      reportCheckpointFailure(error);
      notice('This window is staying open because its latest draft could not be preserved. Try Save As, then close again.',12000);
    }finally{
      if(!native)$('#app').inert=false;
      closing=false;
    }
  }
}

function wireUI(){
  $('#mode-toggle').onclick=toggleMode;$('#theme-button').onclick=themeMenu;
  for(const button of document.querySelectorAll('[data-format]')){
    button.onmousedown=event=>event.preventDefault();
    button.onclick=()=>{
      if(button.dataset.format==='link')linkDialog();
      else if(button.dataset.format==='breakLink'){editor.selection();editor.breakLinks();}
      else editor.format(button.dataset.format);
    };
  }
  $('#block-style').onchange=event=>editor.format(event.target.value);
  $('#calc-tab').onclick=()=>setPane('calculator',!calcShown);$('#sheet-tab').onclick=()=>setPane('spreadsheet',!sheetShown);
  $('#calc-insert').onclick=insertCalculator;
  $('#calc-copy').onmousedown=event=>event.preventDefault();
  $('#calc-copy').onclick=copyCalcResult;
  $('#calc-result').onclick=copyCalcResult;
  $('#calc-expression').oninput=event=>{calcAfterEquals=false;calcHistoryIndex=-1;updateCalculator(event.target.value);};
  $('#calc-expression').onkeydown=event=>{
    if(!event.altKey&&!event.ctrlKey&&!event.metaKey){
      if(event.key==='Enter'){event.preventDefault();updateCalculator(event.target.value,{equal:true});return;}
      if(event.key==='Escape'){event.preventDefault();calcHistoryIndex=-1;calcAfterEquals=false;updateCalculator('');return;}
      if(event.key==='ArrowUp'&&recallCalcHistory(-1,event.target)){event.preventDefault();return;}
      if(event.key==='ArrowDown'&&recallCalcHistory(1,event.target)){event.preventDefault();return;}
    }
  };
  const keys=['C','%','⌫','÷','7','8','9','×','4','5','6','−','1','2','3','+','±','0','.','='];
  for(const key of keys){const button=document.createElement('button');button.textContent=key;button.ariaLabel=key==='⌫'?'Backspace':key==='C'?'Clear':key;button.className=key==='='?'equals':/[^0-9.]/.test(key)?'operator':'';button.onmousedown=event=>event.preventDefault();button.onclick=()=>{let text=$('#calc-expression').value;if(key==='C')text='';else if(key==='⌫')text=text.slice(0,-1);else if(key==='='){updateCalculator(text,{equal:true});return;}else if(key==='±')text=text.startsWith('-(')&&text.endsWith(')')?text.slice(2,-1):'-('+(text||'0')+')';else{if(calcAfterEquals)text=/^[0-9.]$/.test(key)?'':formatNumber(calcValue);text+=key;}calcAfterEquals=false;updateCalculator(text);};$('#calc-keys').append(button);}
  $('#document-pane').addEventListener('contextmenu',event=>{event.preventDefault();const selection=editor.selection();const numeric=inspectNumericSelection(selection.text);openPopup([
    {label:'Send to calc',shortcut:'Alt+Shift+→',disabled:!numeric.valid,action:sendToCalculator},
    {label:'Append equation result',shortcut:'Alt+Ctrl+Shift+→',disabled:!numeric.valid||!numeric.isEquation,action:evaluateInline},
    {label:'Send to spreadsheet',shortcut:'Alt+Ctrl+→',disabled:!selection.text,action:sendToSpreadsheet},
    {separator:true},{label:'Copy',shortcut:'Ctrl+C',disabled:!selection.text,action:()=>platform.writeClipboard?platform.writeClipboard(selection.text):navigator.clipboard.writeText(selection.text)},
    {label:'Cut',shortcut:'Ctrl+X',disabled:!selection.text,action:()=>clipboardEdit('cut')},
    {label:'Paste',shortcut:'Ctrl+V',action:()=>clipboardEdit('paste')},
    {label:'Select all',shortcut:'Ctrl+A',action:()=>editor.selectAll()}
  ],event.clientX,event.clientY);});
  document.addEventListener('pointerdown',event=>{if(event.target.closest('#sheet-content')&&!syncRawWorkbook()){event.preventDefault();event.stopImmediatePropagation();}},true);
  $('#document-pane').addEventListener('focusout',event=>{
    if(event.relatedTarget&&event.currentTarget.contains(event.relatedTarget))return;
    if(workbook.linkedCells&&!syncingLinks){syncDocumentCellEdits();refreshCellLinks();}
  });
  document.addEventListener('focusin',event=>{if(event.target.closest('#sheet-content'))lastFocus='spreadsheet';else if(event.target.closest('#document-pane'))lastFocus='document';else if(event.target.closest('#calculator'))lastFocus='calculator';});
  document.addEventListener('keydown',event=>{
    if(replacing||closing){event.preventDefault();return;}
    if(event.isComposing||event.keyCode===229||$('#modal').open)return;
    const key=event.key,code=event.code,ctrl=event.ctrlKey||event.metaKey;
    if(event.altKey&&ctrl&&event.shiftKey&&key==='ArrowRight'){event.preventDefault();evaluateInline();return;}
    if(event.altKey&&!event.shiftKey&&ctrl){const action={ArrowRight:sendToSpreadsheet,ArrowLeft:insertSpreadsheet,ArrowUp:()=>setPane('spreadsheet',true),ArrowDown:()=>setPane('spreadsheet',false)}[key]||(code==='NumpadEnter'?insertSpreadsheet:null);if(action){event.preventDefault();action();return;}}
    if(event.altKey&&event.shiftKey&&!ctrl){const action={ArrowRight:sendToCalculator,ArrowLeft:insertCalculator,ArrowUp:()=>setPane('calculator',true),ArrowDown:()=>setPane('calculator',false)}[key]||(code==='NumpadEnter'?insertCalculator:null);if(action){event.preventDefault();action();return;}}
    if(event.altKey)return;
    if(ctrl&&key==='Tab'){event.preventDefault();toggleMode();return;}
    if(ctrl&&key.toLowerCase()==='k'&&lastFocus==='document'){event.preventDefault();linkDialog();return;}
    if(ctrl&&['b','i'].includes(key.toLowerCase())&&editor.mode==='raw'&&lastFocus==='document'){event.preventDefault();editor.format(key.toLowerCase()==='b'?'bold':'italic');return;}
    if(!native&&ctrl){const action={n:()=>event.shiftKey?platform.newWindow():command('new-document'),o:()=>command('open'),s:()=>save(event.shiftKey),f:()=>findOpen(),h:()=>findOpen(true)}[key.toLowerCase()];if(action){event.preventDefault();action();return;}}
    if(!native&&key==='F1'){event.preventDefault();help();}
    if(key==='Escape'&&!$('#find-bar').hidden){event.preventDefault();closeFind();return;}
  },true);
  const hasDroppedFiles=event=>{
    const types=event.dataTransfer?.types;
    return Boolean(types&&Array.from(types).includes('Files'));
  };
  window.addEventListener('dragover',event=>{
    if(!hasDroppedFiles(event))return;
    event.preventDefault();
    if(event.dataTransfer)event.dataTransfer.dropEffect='copy';
  });
  window.addEventListener('drop',event=>{
    if(!hasDroppedFiles(event))return;
    const files=Array.from(event.dataTransfer?.files||[]);
    if(!files.length)return;
    event.preventDefault();
    for(const file of files){
      if(typeof platform.openDroppedFile==='function'){
        Promise.resolve(platform.openDroppedFile(file))
          .then(res=>{if(res&&res.ok===false&&res.error)notice(res.error,6500);})
          .catch(error=>notice('Could not open dropped file: '+error.message,6500));
      }else if(typeof platform.importFile==='function'){
        Promise.resolve(platform.importFile(file)).catch(error=>notice('Could not open dropped file: '+error.message,6500));
      }
    }
  });
  $('#find-case').onclick=event=>toggleFindOption('caseSensitive',event.currentTarget);
  $('#find-word').onclick=event=>toggleFindOption('wholeWord',event.currentTarget);
  $('#find-regex').onclick=event=>toggleFindOption('regex',event.currentTarget);
  $('#find-input').oninput=refreshFind;
  $('#find-input').onkeydown=event=>{
    if(event.key==='Enter'){event.preventDefault();findNext(event.shiftKey?-1:1);}
    else if(event.key==='Escape'){event.preventDefault();closeFind();}
  };
  $('#replace-input').onkeydown=event=>{
    if(event.key==='Enter'){event.preventDefault();replaceOne();}
    else if(event.key==='Escape'){event.preventDefault();closeFind();}
  };
  $('#find-next').onclick=()=>findNext(1);$('#find-prev').onclick=()=>findNext(-1);$('#find-close').onclick=closeFind;$('#replace-one').onclick=replaceOne;$('#replace-all').onclick=replaceAll;
  $('#sidebar-resizer').addEventListener('pointerdown',event=>{const startX=event.clientX,startWidth=$('#sidebar').offsetWidth;event.target.setPointerCapture(event.pointerId);const move=e=>{document.documentElement.style.setProperty('--sidebar-width',Math.max(250,Math.min(innerWidth-260,startWidth+startX-e.clientX))+'px');sheet.refresh();};const end=()=>{event.target.removeEventListener('pointermove',move);event.target.removeEventListener('pointerup',end);};event.target.addEventListener('pointermove',move);event.target.addEventListener('pointerup',end);});
  $('#sidebar-resizer').onkeydown=event=>{if(['ArrowLeft','ArrowRight'].includes(event.key)){event.preventDefault();const width=$('#sidebar').offsetWidth+(event.key==='ArrowLeft'?20:-20);document.documentElement.style.setProperty('--sidebar-width',Math.max(250,Math.min(innerWidth-260,width))+'px');sheet.refresh();}};
  for(const button of document.querySelectorAll('[data-action]'))button.onclick=()=>command(button.dataset.action);
  if(!native){$('#web-menu').hidden=false;for(const button of document.querySelectorAll('[data-menu]'))button.onclick=()=>{const rect=button.getBoundingClientRect();let items;
    if(button.dataset.menu==='file')items=[{label:'New Markpad',shortcut:'Ctrl+N',action:()=>command('new-document')},{label:'New Markpad Window',shortcut:'Ctrl+Shift+N',action:()=>platform.newWindow()},{label:'Open…',shortcut:'Ctrl+O',action:()=>command('open')},{label:'Save',shortcut:'Ctrl+S',action:()=>save()},{label:'Save As…',shortcut:'Ctrl+Shift+S',action:()=>save(true)},{separator:true},{label:'Recent files & drafts',action:showRecents}];
    else if(button.dataset.menu==='edit')items=[{label:'Undo',shortcut:'Ctrl+Z',action:()=>command('undo')},{label:'Redo',shortcut:'Ctrl+Y',action:()=>command('redo')},{separator:true},{label:'Find',shortcut:'Ctrl+F',action:()=>findOpen()},{label:'Replace',shortcut:'Ctrl+H',action:()=>findOpen(true)}];
    else items=[{label:'Formatted / Raw',shortcut:'Ctrl+Tab',action:toggleMode},{label:'Word Wrap',action:()=>$('#word-wrap-button').click()},{label:calcShown?'Hide Calculator':'Show Calculator',shortcut:calcShown?'Alt+Shift+↓':'Alt+Shift+↑',action:()=>setPane('calculator',!calcShown)},{label:sheetShown?'Hide Spreadsheet':'Show Spreadsheet',shortcut:sheetShown?'Alt+Ctrl+↓':'Alt+Ctrl+↑',action:()=>setPane('spreadsheet',!sheetShown)},{separator:true},...['system','light','dark'].map(value=>({label:(theme===value?'✓ ':'')+value[0].toUpperCase()+value.slice(1),action:()=>chooseTheme(value)}))];openPopup(items,rect.left,rect.bottom);};$('#browser-open').onchange=async event=>{if(event.target.files[0]){sheet.commitEditing();await checkpoint();platform.importFile(event.target.files[0]);}};
    window.addEventListener('pagehide',()=>{try{sheet.commitEditing();platform.checkpoint({markdown:getSource({allowBodyFallback:true}),dirty,name:session.name,mode:editor.mode});}catch{}});
  }
}

async function start(){
  session=await platform.bootstrap();applyTheme(session.theme);const parsed=parseDocument(session.markdown||'');workbook=parsed.workbook;invalidateWorkbookCache();savedSource=session.dirty?null:session.markdown||'';dirty=Boolean(session.dirty);
  savedBytes=Number.isFinite(session.savedBytes)?session.savedBytes:session.path&&!session.dirty?utf8ByteCount(session.markdown||''):0;
  crashedDrafts=Array.isArray(session.crashedDrafts)?session.crashedDrafts:[];
  const requiresRaw=Boolean(parsed.warnings.length)||needsRawPreservation(parsed.body);
  const giantRawDefault=!requiresRaw&&parsed.body.length>GIANT_RAW_THRESHOLD;
  const progressive=!requiresRaw&&!giantRawDefault&&parsed.body.length>WORKER_FORMAT_THRESHOLD;
  editor=new DocumentEditor({
    onChange:()=>{if(editor?.mode==='raw')rawChangedSinceSync=true;editChanged();},onSelection:status,
    copyText:async text=>{
      try{await(platform.writeClipboard?platform.writeClipboard(text):navigator.clipboard.writeText(text));notice('Code copied.');}
      catch(error){notice('Could not copy code: '+error.message);}
    },
  });
  editor.setBody(requiresRaw||giantRawDefault||progressive?'':parsed.body);
  if(progressive)beginFormatting(parsed.body);
  sheet=new SpreadsheetView({element:$('#sheet-content'),workbook,onNotice:notice,onInsert:insertSpreadsheet,onChange:worksheetChanged});
  workbook=sheet.workbook; // share the validated workbook so link metadata and cell edits remain atomic
  invalidateWorkbookCache();
  wireUI();
  editor.raw.addEventListener('compositionstart',()=>composing=true);editor.raw.addEventListener('compositionend',()=>{composing=false;if(formatPending)queueFormatting(350);});
  if(workbook.sheets.some(worksheet=>Object.values(worksheet.cells).some(value=>value!=='')))setPane('spreadsheet',true);
  new ResizeObserver(()=>scheduleSidebarPlacement()).observe(editor.richElement);
  new ResizeObserver(()=>scheduleSidebarPlacement()).observe(editor.raw);
  window.addEventListener('resize',scheduleSidebarPlacement);
  platform.onCommand(action=>Promise.resolve(command(action)).catch(error=>notice(error.message)));platform.onTheme(applyTheme);
  if(requiresRaw){
    editor.switchMode('raw',{fullSource:session.markdown});
    rememberRawWorkbookTail(editor.raw.value);
    updateModeLabel();
    showDocumentWarnings([...parsed.warnings,'Opened in raw mode to preserve extended source exactly, or keep this large document responsive.']);
  }else if(giantRawDefault){
    editor.switchMode('raw',{fullSource:session.markdown});
    rememberRawWorkbookTail(editor.raw.value);
    editor.richElement.classList.add('large-document');
    editor.raw.spellcheck=false;
    giantRawBanner=true;
    updateModeLabel();
    showDocumentWarnings(parsed.warnings);
  }else{
    showDocumentWarnings(parsed.warnings);
  }
  syncDocumentCellEdits();
  loaded=true;window.markpadLoadTiming={editableMs:performance.now()};scheduleSidebarPlacement();refreshTitle();status();sizeStatus({immediate:true});$('#document-state').textContent=session.recovered?'Recovered draft':dirty?'Draft preserved':session.path?'Saved':'New note';editor.focus();
  // An intentionally small integration surface keeps separate UI enhancements
  // decoupled from the editor's dependency-heavy bundle and preserves recovery.
  window.markpadApp=Object.freeze({editor:()=>editor, sheet:()=>sheet, platform:()=>platform, managesScrollbar:true});
  document.dispatchEvent(new Event('markpad:ready'));
  // A small, read-only inspection surface aids desktop smoke verification.
  window.markpadInspect=Object.freeze({source:()=>getSource({allowBodyFallback:true}),state:()=>({mode:editor.mode,dirty,calcShown,sheetShown,calculator:calcValue,theme,formatPending,release:'tables-links-logo-2026-11-09',savedBytes,sheets:workbook.sheets.map(s=>({id:s.id,name:s.name,cells:{...s.cells},columnWidths:{...s.columnWidths},rowHeights:{...s.rowHeights}}))})});
}
start().catch(error=>{$('#document-state').textContent='Could not open editor';notice(error.message,20000);console.error(error);});
