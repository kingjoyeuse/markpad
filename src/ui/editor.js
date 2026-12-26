import {Editor,InputRule,Extension,Node} from '@tiptap/core';
import StarterKit from '@tiptap/starter-kit';
import {Markdown,MarkdownManager} from '@tiptap/markdown';
import {TableKit} from '@tiptap/extension-table';
import TaskList from '@tiptap/extension-task-list';
import TaskItem from '@tiptap/extension-task-item';
import Image from '@tiptap/extension-image';
import Placeholder from '@tiptap/extension-placeholder';
import {TextSelection,AllSelection,Plugin} from '@tiptap/pm/state';
import {closeHistory} from '@tiptap/pm/history';
import {Decoration,DecorationSet} from '@tiptap/pm/view';
import {ExpandableTables} from './table-editing.js';
import {LinkedCellEditing} from './linked-cell-editing.js';
import {cellLinkId,CELL_LINK_PREFIX,linkedDisplay,findRawCellLinks,mapSourceOffset} from '../core/linked-cells.js';
import {createEvaluator} from '../core/workbook.js';
import {CodeHighlight} from './code-highlight.js';
import {FIND_META,findTextMatches,findDocMatches,createFindHighlight} from './find-highlight.js';
import {mapDocumentPositions} from './source-position.js';
import {htmlSourceExtensions} from './html-source.js';
import {configureMarkdownTabs,computeCodeEnter,computeCodeClosingOutdent,computeCodeTab,findRawCodeFence} from '../core/code-indent.js';
import {
  createMarkpadStarterKit,
  createSafeImage,
  isAllowedLinkUri,
  configureMarkdownEscapes,
  checkRawPreservation,
  normalizeVscodePastedHTML,
} from './markdown-extensions.js';

const MarkpadTaskItem=TaskItem.extend({
  addInputRules(){
    return [new InputRule({
      find:/^\s*\[([ xX])\]\s$/,
      handler:({range,match,chain})=>{
        if(!this.editor.isActive('bulletList'))return null;
        chain().deleteRange(range).liftListItem('listItem').toggleTaskList()
          .updateAttributes('taskItem',{checked:match[1].toLowerCase()==='x'}).run();
      }
    }),...(this.parent?.()||[])];
  }
});

const MarkpadStarterKit=createMarkpadStarterKit(StarterKit);
const SafeImage=createSafeImage(Image);
const FindHighlight=createFindHighlight({Extension,Plugin,Decoration,DecorationSet});

function detectCRLF(text){
  const s=String(text??'');
  return s.includes('\r\n')&&!/(?<!\r)\n|\r(?!\n)/.test(s);
}

export class DocumentEditor {
  constructor({onChange,onSelection,onMode,copyText}) {
    this.onChange=onChange;this.onSelection=onSelection;this.onMode=onMode;
    this.richElement=document.querySelector('#rich-editor');this.raw=document.querySelector('#raw-editor');
    this.mode='formatted';this.originalSource='';this.richChanged=false;this.loading=false;this.rawUndo=[];this.rawRedo=[];
    this.hasBOM=false;this.useCRLF=false;this.serializedDoc=null;this.serializedBody='';this.hasFindHighlights=false;
    configureMarkdownTabs(MarkdownManager);
    configureMarkdownEscapes(MarkdownManager);
    this.editor=new Editor({element:this.richElement,extensions:[
      MarkpadStarterKit.configure({underline:true,link:{openOnClick:false,autolink:false,markdownLinks:true,defaultProtocol:'https',isAllowedUri:isAllowedLinkUri}}),
      Markdown.configure({markedOptions:{gfm:true},indentation:{style:'space',size:2}}),
      TableKit.configure({table:{resizable:false}}),TaskList,MarkpadTaskItem.configure({nested:true}),
      ...htmlSourceExtensions(Node,MarkdownManager),
      SafeImage,ExpandableTables,LinkedCellEditing,CodeHighlight.configure({copyText}),FindHighlight,Placeholder.configure({placeholder:'Start writing…'})
    ],content:'',contentType:'markdown',editorProps:{
      attributes:{'aria-label':'Formatted Markdown editor','role':'textbox','aria-multiline':'true',spellcheck:'true'},
      transformPastedHTML:html=>normalizeVscodePastedHTML(html),
      handleClick:(view,pos,event)=>{if(event.target.closest('a')){event.preventDefault();return true;}return false;},
      handleKeyDown:(view,event)=>this.handleDocumentKeyDown(view,event)
    },
    onUpdate:()=>{if(this.loading)return;this.richChanged=true;this.onChange?.();},
    onSelectionUpdate:()=>this.onSelection?.(),onFocus:()=>this.onSelection?.()});
    document.addEventListener('pointerdown',event=>{
      if(this.mode==='formatted'&&!this.richElement.contains(event.target))this.syncRichSelection();
    },true);
    this.richElement.addEventListener('focusout',()=>this.syncRichSelection(true));
    this.raw.addEventListener('beforeinput',()=>this.recordRawUndo());
    this.raw.addEventListener('input',()=>{this.rawRedo=[];this.onChange?.();this.onSelection?.();});
    this.raw.addEventListener('select',()=>this.onSelection?.());this.raw.addEventListener('keyup',()=>this.onSelection?.());
    this.raw.addEventListener('click',()=>this.onSelection?.());
    this.raw.addEventListener('keydown',event=>{
      if(event.isComposing||event.keyCode===229)return;
      if((event.ctrlKey||event.metaKey)&&!event.altKey&&event.key.toLowerCase()==='z'){event.preventDefault();event.shiftKey?this.redo():this.undo();}
      else if((event.ctrlKey||event.metaKey)&&!event.altKey&&event.key.toLowerCase()==='y'){event.preventDefault();this.redo();}
      else if(event.key==='Tab'&&!event.ctrlKey&&!event.altKey){event.preventDefault();this.rawTab(event.shiftKey);}
      else if(event.key==='Enter'&&!event.ctrlKey&&!event.metaKey&&!event.altKey&&!event.shiftKey){
        const fence=findRawCodeFence(this.raw.value,this.raw.selectionStart);
        if(fence&&this.raw.selectionEnd<=fence.contentEnd){
          const plan=computeCodeEnter(this.raw.value.slice(fence.contentStart,fence.contentEnd),this.raw.selectionStart-fence.contentStart,this.raw.selectionEnd-fence.contentStart,{allowExit:false});
          event.preventDefault();this.recordRawUndo();this.rawRedo=[];
          this.raw.setRangeText(plan.insert,fence.contentStart+plan.replaceFrom,fence.contentStart+plan.replaceTo,'end');
          const cursor=fence.contentStart+plan.replaceFrom+plan.cursorOffset;
          this.raw.setSelectionRange(cursor,cursor);this.onChange?.();this.onSelection?.();
        }
      }else if(['}',']',')'].includes(event.key)&&!event.ctrlKey&&!event.metaKey&&!event.altKey&&this.raw.selectionStart===this.raw.selectionEnd){
        const fence=findRawCodeFence(this.raw.value,this.raw.selectionStart);
        if(fence){
          const plan=computeCodeClosingOutdent(this.raw.value.slice(fence.contentStart,fence.contentEnd),this.raw.selectionStart-fence.contentStart,this.raw.selectionEnd-fence.contentStart,event.key);
          if(plan){
            event.preventDefault();this.recordRawUndo();this.rawRedo=[];
            this.raw.setRangeText(plan.insert,fence.contentStart+plan.replaceFrom,fence.contentStart+plan.replaceTo,'end');
            const cursor=fence.contentStart+plan.replaceFrom+plan.cursorOffset;
            this.raw.setSelectionRange(cursor,cursor);this.onChange?.();this.onSelection?.();
          }
        }
      }
    });
  }
  /** Keep Tab inside the document and auto-indent inside fenced code blocks. */
  handleDocumentKeyDown(view,event){
    if(event.isComposing||event.keyCode===229||event.ctrlKey||event.metaKey||event.altKey)return false;
    const state=view.state,{$from,$to}=state.selection;
    let block=null;
    for(let depth=$from.depth;depth>=0;depth--){
      if($from.node(depth).type.name==='codeBlock'){
        const end=$from.end(depth);
        if($to.pos<=end)block={node:$from.node(depth),start:$from.start(depth)};
        break;
      }
    }
    if(event.key==='Tab'){
      event.preventDefault();
      if(block){
        if(!event.shiftKey&&(state.selection.empty||!block.node.textContent.slice(state.selection.from-block.start,state.selection.to-block.start).includes('\n'))){
          view.dispatch(state.tr.insertText('\t').scrollIntoView());
        }else{
          const plan=computeCodeTab(block.node.textContent,state.selection.from-block.start,state.selection.to-block.start,{outdent:event.shiftKey});
          if(plan){
            const tr=state.tr.insertText(plan.insert,block.start+plan.replaceFrom,block.start+plan.replaceTo);
            tr.setSelection(TextSelection.create(tr.doc,block.start+plan.selectionFrom,block.start+plan.selectionTo));
            view.dispatch(tr.scrollIntoView());
          }
        }
      }else if(event.shiftKey){
        if(!this.editor.commands.liftListItem('listItem')&&!this.editor.commands.liftListItem('taskItem')&&$from.parent.isTextblock){
          let lineChildPos=0;
          $from.parent.forEach((child,offset)=>{
            if(offset>=$from.parentOffset)return;
            if(child.type.name==='hardBreak')lineChildPos=offset+child.nodeSize;
            else if(child.isText){
              const nl=child.text.lastIndexOf('\n',Math.min(child.text.length,$from.parentOffset-offset)-1);
              if(nl!==-1)lineChildPos=offset+nl+1;
            }
          });
          const prefix=$from.parent.textBetween(lineChildPos,Math.min($from.parent.content.size,lineChildPos+4),'','\uFFFC').match(/^(?:\t| {1,4})/);
          if(prefix){
            const delStart=$from.start()+lineChildPos;
            view.dispatch(state.tr.delete(delStart,delStart+prefix[0].length).scrollIntoView());
          }
        }
      }else if(!this.editor.commands.sinkListItem('listItem')&&!this.editor.commands.sinkListItem('taskItem')){
        view.dispatch(state.tr.insertText('\t').scrollIntoView());
      }
      return true;
    }
    if(event.key==='Enter'&&!event.shiftKey&&block){
      const plan=computeCodeEnter(block.node.textContent,state.selection.from-block.start,state.selection.to-block.start,{allowExit:true});
      event.preventDefault();
      if(plan.exitCodeBlock){
        this.editor.chain().command(({tr})=>{if(plan.deleteTo>plan.deleteFrom)tr.delete(block.start+plan.deleteFrom,block.start+plan.deleteTo);return true;}).exitCode().run();
      }else{
        const tr=state.tr.insertText(plan.insert,block.start+plan.replaceFrom,block.start+plan.replaceTo);
        tr.setSelection(TextSelection.create(tr.doc,block.start+plan.replaceFrom+plan.cursorOffset));
        view.dispatch(tr.scrollIntoView());
      }
      return true;
    }
    if(['}',']',')'].includes(event.key)&&block&&state.selection.empty){
      const plan=computeCodeClosingOutdent(block.node.textContent,state.selection.from-block.start,state.selection.to-block.start,event.key);
      if(plan){
        event.preventDefault();
        const tr=state.tr.insertText(plan.insert,block.start+plan.replaceFrom,block.start+plan.replaceTo);
        tr.setSelection(TextSelection.create(tr.doc,block.start+plan.replaceFrom+plan.cursorOffset));
        view.dispatch(tr.scrollIntoView());
        return true;
      }
    }
    return false;
  }
  rawTab(outdent){
    const plan=computeCodeTab(this.raw.value,this.raw.selectionStart,this.raw.selectionEnd,{outdent});
    if(!plan)return;
    this.recordRawUndo();this.rawRedo=[];
    this.raw.setRangeText(plan.insert,plan.replaceFrom,plan.replaceTo,'preserve');
    this.raw.setSelectionRange(plan.selectionFrom,plan.selectionTo);
    this.raw.focus();this.onChange?.();this.onSelection?.();
  }
  trimRawHistory(){
    const bytes=()=>[...this.rawUndo,...this.rawRedo].reduce((n,item)=>n+item.value.length*2,0);
    while(this.rawUndo.length+this.rawRedo.length>150||bytes()>8*1024*1024){
      // Keep one most-recent snapshot even for an unusually large raw file.
      if(this.rawUndo.length>1)this.rawUndo.shift();
      else if(this.rawRedo.length>1)this.rawRedo.shift();
      else if(this.rawUndo.length&&this.rawRedo.length)this.rawRedo.shift();
      else break;
    }
  }
  recordRawUndo(){const last=this.rawUndo.at(-1);if(!last||last.value!==this.raw.value){this.rawUndo.push({value:this.raw.value,start:this.raw.selectionStart,end:this.raw.selectionEnd});this.trimRawHistory();}}
  setBodyJSON(source,json){this.replaceLoadedContent(source,json,{emitUpdate:false});}
  /** Loading/reformatting is not a user edit, and must not join the first typed
   * change in the undo history (which could otherwise undo the whole load). */
  replaceLoadedContent(source,content,options){
    this.loading=true;
    try{
      const raw=String(source??'');
      this.hasBOM=raw.startsWith('\uFEFF');
      const clean=this.hasBOM?raw.slice(1):raw;
      this.originalSource=raw;this.richChanged=false;this.serializedDoc=null;
      this.useCRLF=detectCRLF(clean);
      this.richElement.classList.toggle('large-document',clean.length>65536);
      const parsedContent=typeof content==='string'&&content.startsWith('\uFEFF')?content.slice(1):content;
      this.editor.chain().setMeta('addToHistory',false).setContent(parsedContent,options).run();
      this.editor.view.dispatch(closeHistory(this.editor.state.tr));
    }finally{this.loading=false;}
  }
  showFastText(source,{keepSelection=false}={}){
    const raw=String(source??'');
    const bom=raw.startsWith('\uFEFF');
    if(bom)this.hasBOM=true;
    else if(!keepSelection)this.hasBOM=false;
    const visible=bom?raw.slice(1):raw;
    if(visible.includes('\n')||visible.includes('\r'))this.useCRLF=detectCRLF(visible);
    const start=keepSelection?Math.min(this.raw.selectionStart,visible.length):0;
    const end=keepSelection?Math.min(this.raw.selectionEnd,visible.length):0;
    this.raw.value=visible;
    const snapshotSource=this.hasBOM&&!raw.startsWith('\uFEFF')?'\uFEFF'+raw:raw;
    this.rawSnapshot={source:snapshotSource,value:this.raw.value};
    this.richElement.hidden=true;this.raw.hidden=false;this.mode='raw';
    this.raw.setSelectionRange(start,end);this.raw.spellcheck=false;
    this.richElement.classList.add('large-document');
  }
  setBody(source){this.replaceLoadedContent(source,source,{contentType:'markdown',emitUpdate:false});}
  getBody(){
    if(!this.richChanged)return this.originalSource;
    const doc=this.editor.state.doc;
    if(this.serializedDoc!==doc){
      let markdown=this.editor.getMarkdown();
      if(this.useCRLF)markdown=markdown.replace(/\r?\n/g,'\r\n');
      if(this.hasBOM&&!markdown.startsWith('\uFEFF'))markdown='\uFEFF'+markdown;
      this.serializedBody=markdown;this.serializedDoc=doc;
    }
    return this.serializedBody;
  }
  getRaw(){
    if(this.rawSnapshot?.value===this.raw.value)return this.rawSnapshot.source;
    let value=this.raw.value;
    if(this.useCRLF)value=value.replace(/\r?\n/g,'\r\n');
    if(this.hasBOM&&!value.startsWith('\uFEFF'))value='\uFEFF'+value;
    return value;
  }
  setRaw(source,{history=false,preserveFormat=false}={}){
    if(history){this.recordRawUndo();this.rawRedo=[];}
    const raw=String(source??'');
    const bom=raw.startsWith('\uFEFF');
    if(!preserveFormat){
      this.hasBOM=bom;
      if(raw.includes('\n')||raw.includes('\r'))this.useCRLF=detectCRLF(bom?raw.slice(1):raw);
    }else if(bom){
      this.hasBOM=true;
    }
    const visible=bom?raw.slice(1):raw;
    this.raw.value=visible;
    let canonical=raw;
    if(preserveFormat){
      canonical=this.useCRLF?visible.replace(/\r?\n/g,'\r\n'):visible;
      if(this.hasBOM&&!canonical.startsWith('\uFEFF'))canonical='\uFEFF'+canonical;
    }
    this.rawSnapshot={source:canonical,value:this.raw.value};
    this.onSelection?.();
  }
  switchMode(mode,{body,fullSource,json,preserveFocus=false}={}){
    if(mode===this.mode)return;
    const priorFocus=preserveFocus?document.activeElement:null;
    const restoreFocus=priorFocus&&!this.raw.contains(priorFocus)&&!this.richElement.contains(priorFocus);
    let range;
    if(mode==='raw'){
      this.syncRichSelection(true);
      const nextSource=String(fullSource??this.getBody());
      const hasBom=nextSource.startsWith('\uFEFF');
      if(hasBom)this.hasBOM=true;
      const visible=hasBom?nextSource.slice(1):nextSource;
      if(visible.includes('\n')||visible.includes('\r'))this.useCRLF=detectCRLF(visible);
      const bodyForMap=this.getBody();
      const cleanBodyForMap=bodyForMap.startsWith('\uFEFF')?bodyForMap.slice(1):bodyForMap;
      const mapping=mapDocumentPositions(cleanBodyForMap,this.editor.state.doc);
      const sel=this.editor.state.selection;
      range=[mapping.toRaw(sel.from),mapping.toRaw(sel.to)];
      if(this.raw.value!==visible){this.rawUndo=[];this.rawRedo=[];}
      this.raw.value=visible;this.rawSnapshot={source:nextSource,value:this.raw.value};
      this.raw.spellcheck=visible.length<=65536;
      this.richElement.hidden=true;this.raw.hidden=false;this.mode='raw';
      this.raw.focus({preventScroll:true});
      this.raw.setSelectionRange(Math.min(range[0],visible.length),Math.min(range[1],visible.length));
    }else{
      const oldRaw=this.raw.value,start=this.raw.selectionStart,end=this.raw.selectionEnd;
      if(body!==undefined){if(json)this.setBodyJSON(body,json);else this.setBody(body);}
      if(start===0&&end===0)range=[1,1];else{
        const mapSource=String(body??oldRaw);
        const cleanMap=mapSource.startsWith('\uFEFF')?mapSource.slice(1):mapSource;
        const mapping=mapDocumentPositions(cleanMap,this.editor.state.doc);
        range=[mapping.toRich(start),mapping.toRich(end)];
      }
      this.richElement.hidden=false;this.raw.hidden=true;this.mode='formatted';
      const pm=this.editor.state.doc;
      const selection=TextSelection.between(pm.resolve(Math.max(0,Math.min(pm.content.size,range[0]))),pm.resolve(Math.max(0,Math.min(pm.content.size,range[1]))));
      this.editor.view.dispatch(this.editor.state.tr.setSelection(selection));
      this.editor.view.focus();
    }
    if(restoreFocus&&priorFocus.isConnected)priorFocus.focus({preventScroll:true});
    this.onMode?.(this.mode);this.onSelection?.();
    const nextMode=this.mode;
    requestAnimationFrame(()=>{if(this.mode===nextMode)this.centerCurrentSelection();});
  }
  /** Center the current selection instead of accepting the browser's usual
   * scroll-to-end behavior following a contenteditable/textarea mode switch. */
  centerCurrentSelection(){
    if(this.mode==='formatted'){
      const view=this.editor.view,container=this.richElement,selection=view.state.selection;
      try{
        const first=view.coordsAtPos(selection.from),last=view.coordsAtPos(selection.to);
        const target=(first.top+last.top)/2;
        container.scrollTop+=target-container.getBoundingClientRect().top-container.clientHeight/2;
      }catch{/* A transient unmounted DOM node may not have coordinates yet. */}
    }else{
      const raw=this.raw,center=Math.floor((raw.selectionStart+raw.selectionEnd)/2);
      if(center>400000){
        let rows=0;
        const val=raw.value;
        for(let i=0;i<center;i++)if(val.charCodeAt(i)===10)rows++;
        raw.scrollTop=Math.max(0,rows*parseFloat(getComputedStyle(raw).lineHeight)-raw.clientHeight/2);
        return;
      }
      const style=getComputedStyle(raw),mirror=document.createElement('div');
      Object.assign(mirror.style,{
        position:'absolute',visibility:'hidden',pointerEvents:'none',left:'-99999px',top:'0',
        width:`${raw.clientWidth}px`,whiteSpace:style.whiteSpace,overflowWrap:style.overflowWrap,
        wordBreak:style.wordBreak,tabSize:style.tabSize,font:style.font,
        padding:style.padding,boxSizing:'border-box',border:'0'
      });
      mirror.textContent=raw.value.slice(0,center);
      const marker=document.createElement('span');marker.textContent='\u200b';mirror.append(marker);
      document.body.append(mirror);
      const top=marker.getBoundingClientRect().top-mirror.getBoundingClientRect().top;
      mirror.remove();
      raw.scrollTop=Math.max(0,top-raw.clientHeight/2);
    }
  }
  focus(){this.mode==='raw'?this.raw.focus():this.editor.commands.focus();}
  syncRichSelection(force=false){
    if(this.mode!=='formatted'||(!force&&!this.editor.view.hasFocus()))return;
    const selection=window.getSelection(),view=this.editor.view;
    if(!selection?.anchorNode||!selection.focusNode||!view.dom.contains(selection.anchorNode)||!view.dom.contains(selection.focusNode))return;
    if(!(view.state.selection instanceof TextSelection||view.state.selection instanceof AllSelection))return;
    try{
      const anchor=view.posAtDOM(selection.anchorNode,selection.anchorOffset),head=view.posAtDOM(selection.focusNode,selection.focusOffset);
      const mapped=TextSelection.between(view.state.doc.resolve(anchor),view.state.doc.resolve(head));
      if(!mapped.eq(view.state.selection))view.dispatch(view.state.tr.setSelection(mapped));
    }catch{/* A composition or DOM change may briefly make a native range unmappable. */}
  }
  selection(){this.syncRichSelection();if(this.mode==='raw')return{from:this.raw.selectionStart,to:this.raw.selectionEnd,text:this.raw.value.slice(this.raw.selectionStart,this.raw.selectionEnd)};const {from,to}=this.editor.state.selection;return{from,to,text:this.editor.state.doc.textBetween(from,to,'\n')};}
  insertText(text,{append=false}={}){
    text=String(text);const sel=this.selection();const from=append?sel.to:sel.from;const to=sel.to;
    if(this.mode==='raw'){this.recordRawUndo();this.raw.setRangeText(text,from,to,'end');this.rawRedo=[];this.raw.focus();this.onChange?.();this.onSelection?.();return;}
    const transaction=this.editor.state.tr.insertText(text,from,to);
    const end=Math.min(transaction.doc.content.size,transaction.mapping.map(to,1));
    transaction.setSelection(TextSelection.near(transaction.doc.resolve(end),-1));
    this.editor.view.dispatch(transaction.scrollIntoView());this.editor.view.focus();
  }
  linkedOccurrences(source){
    if(this.mode==='raw')return findRawCellLinks(source??this.raw.value);
    const found=[];
    this.editor.state.doc.descendants((node,pos)=>{
      if(!node.isText)return;
      const mark=node.marks.find(m=>m.type.name==='link'&&cellLinkId(m.attrs.href));if(!mark)return;
      const id=cellLinkId(mark.attrs.href),last=found.at(-1);
      if(last?.id===id&&last.to===pos){last.to=pos+node.nodeSize;last.text+=node.text;}
      else found.push({id,from:pos,to:pos+node.nodeSize,text:node.text,marks:node.marks});
    });
    for(const item of found)item.text=item.text.replace(/\u200b/g,'');
    return found;
  }
  insertLinkedCells(spec){
    if(this.mode==='raw'){this.insertText(spec.table?'\n\n'+spec.markdown+'\n\n':spec.markdown);return;}
    const text=cell=>({type:'text',text:cell.text||'\u200b',marks:[{type:'link',attrs:{href:CELL_LINK_PREFIX+cell.id}}]});
    let content;
    if(spec.table){
      const header={type:'tableRow',content:spec.columns.map(label=>({type:'tableHeader',content:[{type:'paragraph',content:[{type:'text',text:label}]}]}))};
      const rows=spec.matrix.map(row=>({type:'tableRow',content:row.map(cell=>({type:'tableCell',content:[{type:'paragraph',content:[text(cell)]}]}))}));
      content=[{type:'table',content:[header,...rows]},{type:'paragraph'}];
    }else content=[text(spec.matrix[0][0])];
    const {from,to}=this.selection();
    this.editor.view.dispatch(closeHistory(this.editor.state.tr));
    this.editor.chain().focus().insertContentAt({from,to},content).run();
    this.editor.view.dispatch(closeHistory(this.editor.state.tr.setStoredMarks([])));
  }
  refreshLinkedValues(workbook,preserveIds=new Set()){
    if(this.mode!=='formatted')return false;
    const occurrences=this.linkedOccurrences(),evaluate=createEvaluator(workbook),storedMarks=this.editor.state.storedMarks;
    const links=workbook.linkedCells;
    if(!links)return false;
    let tr=this.editor.state.tr,changed=false;
    for(const item of [...occurrences].reverse()){
      if(!Object.hasOwn(links,item.id)||preserveIds.has(item.id))continue;
      const link=links[item.id];if(!link)continue;
      const value=linkedDisplay(workbook,link,evaluate);
      if(item.text===value)continue;
      tr=tr.replaceWith(item.from,item.to,this.editor.schema.text(value||'\u200b',item.marks));changed=true;
    }
    if(changed){
      this.loading=true;
      try{if(!preserveIds.size)closeHistory(tr);
        this.editor.view.dispatch(tr.setStoredMarks(storedMarks).setMeta('addToHistory',false).setMeta('markpad-link-sync',true));this.richChanged=true;}
      finally{this.loading=false;}
    }
    return changed;
  }
  selectRange(from,to,{focus=true,scrollSmooth=false}={}){
    if(this.mode==='raw'){
      if(focus)this.raw.focus({preventScroll:true});
      this.raw.setSelectionRange(from,to);
      let line=1;const val=this.raw.value;
      for(let i=0;i<from&&i<val.length;i++)if(val.charCodeAt(i)===10)line++;
      const lineH=parseFloat(getComputedStyle(this.raw).lineHeight)||24;
      const target=Math.max(0,(line-1)*lineH-this.raw.clientHeight*0.35);
      if(scrollSmooth&&typeof this.raw.scrollTo==='function')this.raw.scrollTo({top:target,behavior:'smooth'});
      else this.raw.scrollTop=target;
    }else{
      const tr=this.editor.state.tr.setSelection(TextSelection.create(this.editor.state.doc,from,to));
      if(!scrollSmooth)tr.scrollIntoView();
      this.editor.view.dispatch(tr);
      if(scrollSmooth){
        try{
          const coords=this.editor.view.coordsAtPos(from);
          const container=this.richElement,box=container.getBoundingClientRect();
          if(coords.top<box.top+48||coords.bottom>box.bottom-48){
            const target=Math.max(0,container.scrollTop+coords.top-box.top-container.clientHeight*0.38);
            if(typeof container.scrollTo==='function')container.scrollTo({top:target,behavior:'smooth'});
            else container.scrollTop=target;
          }
        }catch{this.editor.view.dispatch(this.editor.state.tr.scrollIntoView());}
      }
      if(focus)this.editor.commands.focus();
    }
    this.onSelection?.();
  }
  selectAll(){if(this.mode==='raw'){this.raw.focus();this.raw.select();}else this.editor.chain().focus().selectAll().run();}
  linkRanges(){
    if(this.mode!=='formatted')return [];
    const {doc,selection,schema}=this.editor.state;
    const {from,to,$from}=selection;
    const ranges=[];
    const collect=(block,start)=>{
      let range=null;
      const append=()=>{
        if(range&&(from===to?range.from<=from&&from<=range.to:range.from<to&&range.to>from))ranges.push(range);
      };
      block.forEach((child,offset)=>{
        const mark=child.isText&&schema.marks.link.isInSet(child.marks);
        if(range&&mark&&range.mark.eq(mark)){range.to=start+offset+child.nodeSize;return;}
        append();
        range=mark?{from:start+offset,to:start+offset+child.nodeSize,mark}:null;
      });
      append();
    };
    if(from===to){if($from.parent.isTextblock)collect($from.parent,$from.start());}
    else doc.nodesBetween(from,to,(node,pos)=>{
      if(node.isTextblock){collect(node,pos+1);return false;}
    });
    return from===to?ranges.slice(-1):ranges;
  }
  breakLinks(){
    const ranges=this.linkRanges();
    if(!ranges.length)return;
    const {tr,schema}=this.editor.state;
    for(const range of ranges)tr.removeMark(range.from,range.to,schema.marks.link);
    this.editor.view.dispatch(closeHistory(tr.removeStoredMark(schema.marks.link)));
    this.focus();
    this.onSelection?.();
  }
  applyLink({from,to,text},href,label){
    if(this.mode==='raw'){
      if(href){this.selectRange(from,to);this.insertText('['+label+']('+href+')');}
      return;
    }
    const {tr,schema}=this.editor.state,link=schema.marks.link;
    if(href&&label!==text){
      tr.insertText(label,from,to);
      to=from+label.length;
    }
    if(from!==to){
      tr.removeMark(from,to,link);
      if(href)tr.addMark(from,to,link.create({href}));
      tr.setSelection(TextSelection.between(tr.doc.resolve(from),tr.doc.resolve(to)));
      this.editor.view.dispatch(closeHistory(tr.removeStoredMark(link)));
    }
    this.focus();
    this.onSelection?.();
  }
  undo(){if(this.mode==='formatted')return this.editor.chain().focus().undo().run();const prev=this.rawUndo.pop();if(!prev)return;this.rawRedo.push({value:this.raw.value,start:this.raw.selectionStart,end:this.raw.selectionEnd});this.trimRawHistory();this.raw.value=prev.value;this.raw.setSelectionRange(prev.start,prev.end);this.onChange?.();this.onSelection?.();}
  redo(){if(this.mode==='formatted')return this.editor.chain().focus().redo().run();const next=this.rawRedo.pop();if(!next)return;this.recordRawUndo();this.raw.value=next.value;this.raw.setSelectionRange(next.start,next.end);this.onChange?.();this.onSelection?.();}
  format(kind,value){
    if(this.mode==='raw')return this.formatRaw(kind,value);
    let c=this.editor.chain().focus();
    if(kind==='bold')c.toggleBold();else if(kind==='italic')c.toggleItalic();else if(kind==='underline')c.toggleUnderline();else if(kind==='strike')c.toggleStrike();
    else if(kind==='bulletList')c.toggleBulletList();else if(kind==='orderedList')c.toggleOrderedList();else if(kind==='taskList')c.toggleTaskList();
    else if(kind==='blockquote')c.toggleBlockquote();else if(kind==='code')c.toggleCode();else if(kind==='codeBlock')c.toggleCodeBlock();
    else if(kind==='htmlBlock'){
      const {$to}=this.editor.state.selection;
      c.insertContentAt($to.depth?$to.after(1):$to.pos,{type:'htmlSourceBlock',attrs:{source:'<div>\n</div>'}});
    }
    else if(kind==='horizontalRule')c.setHorizontalRule();else if(kind==='table')c.insertTable({rows:2,cols:1,withHeaderRow:true});
    else if(kind==='paragraph')c.setParagraph();else if(/^h[1-6]$/.test(kind))c.toggleHeading({level:Number(kind.slice(1))});
    else if(kind==='link'){if(!value)c.unsetLink();else c.extendMarkRange('link').setLink({href:value});}
    else return;c.run();
    if(kind==='code')this.onSelection?.();
  }
  formatRaw(kind,value){
    const sel=this.selection();const text=sel.text;let replacement=text;
    const wrappers={bold:'**',italic:'*',strike:'~~',code:'`',underline:'<u>'};
    if(wrappers[kind]){const w=wrappers[kind];replacement=w+(text||'text')+(kind==='underline'?'</u>':w);}
    else if(kind==='link')replacement='['+(text||'link text')+']('+(value||'https://')+')';
    else if(kind==='codeBlock')replacement='\n```\n'+text+'\n```\n';
    else if(kind==='htmlBlock'){
      this.raw.setSelectionRange(sel.to,sel.to);
      replacement='\n\n<div>\n</div>\n\n';
    }
    else if(kind==='horizontalRule')replacement='\n\n---\n\n';
    else if(kind==='table')replacement='\n\n|  |\n| --- |\n|  |\n\n';
    else if(['bulletList','orderedList','taskList','blockquote','paragraph'].includes(kind)||/^h[1-6]$/.test(kind)){
      const source=this.raw.value;const start=source.lastIndexOf('\n',sel.from-1)+1;const endIndex=source.indexOf('\n',sel.to);const end=endIndex===-1?source.length:endIndex;
      const lines=source.slice(start,end).split('\n');const prefix=kind==='bulletList'?'- ':kind==='taskList'?'- [ ] ':kind==='blockquote'?'> ':/^h/.test(kind)?'#'.repeat(Number(kind[1]))+' ':'';
      replacement=lines.map((line,i)=>(kind==='orderedList'?(i+1)+'. ':prefix)+line.replace(/^(#{1,6}\s+|[-*+]\s+(?:\[[ x]\]\s+)?|\d+\.\s+|>\s*)/,'' )).join('\n');
      this.raw.setSelectionRange(start,end);this.insertText(replacement);return;
    }else return;
    this.insertText(replacement);
    if(wrappers[kind]){const start=sel.from+wrappers[kind].length;this.raw.setSelectionRange(start,start+(text||'text').length);}
  }
  active(kind){return this.mode==='formatted'&&this.editor.isActive(kind);}
  activeBlock(){for(let i=1;i<=3;i++)if(this.editor.isActive('heading',{level:i}))return'h'+i;return'paragraph';}
  getText(){return this.mode==='raw'?this.raw.value:this.editor.getText();}
  findMatches(query,options={}){
    if(!query)return[];
    return this.mode==='raw'
      ?findTextMatches(this.raw.value,query,options)
      :findDocMatches(this.editor.state.doc,query,options);
  }
  setFindHighlight(matches=[],currentIndex=-1){
    if(!this.editor?.view)return;
    const list=this.mode==='formatted'&&Array.isArray(matches)?matches:[];
    if(!list.length&&!this.hasFindHighlights)return;
    this.hasFindHighlights=list.length>0;
    this.editor.view.dispatch(
      this.editor.state.tr
        .setMeta(FIND_META,{matches:list,currentIndex:list.length?currentIndex:-1})
        .setMeta('addToHistory',false)
    );
  }
  replaceMatches(matches,value){if(this.mode==='raw'){this.recordRawUndo();let text=this.raw.value;for(const m of [...matches].reverse())text=text.slice(0,m.from)+value+text.slice(m.to);this.raw.value=text;this.onChange?.();return;}let tr=this.editor.state.tr;for(const m of [...matches].reverse())tr=tr.insertText(value,m.from,m.to);this.editor.view.dispatch(tr);}
}

export function needsRawPreservation(source){
  return checkRawPreservation(source);
}
