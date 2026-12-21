'use strict';
const el=id=>document.getElementById(id);
let autoCall=false, profile=false, enabled=false, sequence=0;
function run(action) {
  if(!/^(auto_on|auto_off|global_on|global_off|status|files|forget|record|personal|bridge|import [A-Za-z0-9_-]+)$/.test(action))
    throw Error('Недопустимая команда');
  return new Promise((resolve,reject)=>{
    const cb='noiseCallback'+(++sequence);
    window[cb]=(code,out,err)=>{
      delete window[cb];
      if(Number(code)===0) resolve(out);
      else {
        const log=String(out)+String(err);
        reject(Error(log.includes('No unmuted')?'Нужен активный звонок с включённым микрофоном.':
          log.includes('Finish the call')?'Сначала завершите звонок.':
          /speech|Inconsistent|six seconds/.test(log)?'Недостаточно чистой речи. Попробуйте другую запись.':
          'Операция не выполнена. Проверьте файл или аудиомаршрут.'));
      }
    };
    window.ksu.exec('sh /data/adb/noise-call/run.sh '+action,'{}',cb);
  });
}
function controls(busy) {
  document.querySelectorAll('button,select').forEach(e=>e.disabled=busy);
  el('auto').textContent=autoCall?'Автозапуск включён · отключить':'Включить при соединении';
  el('auto').className=autoCall?'primary':'';
  el('auto').setAttribute('aria-checked',String(autoCall));
  el('use').disabled=busy||!el('files').value;
  el('global').disabled=busy||!profile;
  el('global').setAttribute('aria-checked',String(enabled));
  el('global').textContent=enabled?'Включено · отключить':'Выключено · включить';
  el('global').className=enabled?'primary':'';
  el('del').disabled=busy||!profile;
  el('personal').disabled=busy||autoCall||!profile;
  el('bridge').disabled=busy||autoCall;
}
async function act(action) {
  controls(true);
  try {
    if(action==='files') {
      const out=await run('files');
      autoCall=out.includes('auto=on');
      enabled=out.includes('global=on');
      profile=out.includes('profile=true');
      const list=el('files');
      list.replaceChildren();
      for(const line of out.split(/\r?\n/)) {
        if(!/^FILE [A-Za-z0-9_-]+$/.test(line)) continue;
        const key=line.slice(5);
        const bytes=Uint8Array.from(atob(key.replace(/-/g,'+').replace(/_/g,'/')),c=>c.charCodeAt(0));
        list.add(new Option(new TextDecoder().decode(bytes),key));
      }
      if(!list.length) list.add(new Option('Аудиофайлы не найдены',''));
      el('msg').textContent=profile?'Профиль сохранён на телефоне':'Профиль ещё не создан';
      return;
    }
    if(action==='auto_on'||action==='auto_off') {
      await run(action);
      autoCall=action==='auto_on';
      el('msg').textContent=autoCall?'Автозапуск со следующего звонка':'Автозапуск отключён';
      return;
    }
    if(action==='global_on'||action==='global_off') {
      await run(action);
      enabled=action==='global_on';
      el('msg').textContent=enabled?'Распознавание включено':'Только шумоподавление';
      return;
    }
    const test=action==='personal'||action==='bridge';
    if(!test && profile && !confirm(action==='forget'?'Удалить профиль?':'Заменить текущий профиль?')) return;
    el('msg').textContent=test?'Идёт проверка. Говорите обычным голосом.':action==='record'?'Говорите сейчас. Запись займёт 16 секунд.':'Обработка…';
    await run(action);
    if(action==='forget') enabled=false;
    if(!test) profile=action!=='forget';
    el('msg').textContent=test?'Тест завершён. Уточните у собеседника, как звучал голос.':
      profile?'Профиль сохранён на телефоне':'Профиль удалён';
  } catch(e) { el('msg').textContent=e.message; }
  finally {controls(false);}
}
for(const id of ['record','personal','bridge']) el(id).onclick=()=>act(id);
el('auto').onclick=()=>act(autoCall?'auto_off':'auto_on');
el('global').onclick=()=>act(enabled?'global_off':'global_on');
el('refresh').onclick=()=>act('files');
el('use').onclick=()=>act('import '+el('files').value);
el('del').onclick=()=>act('forget');
act('files');
