"""Tk wizard for the owned-media installer: Sources -> Maps -> Options -> Build -> Done.

The worker thread runs installer.core.build and posts events to a queue; the Tk
loop drains it every 80 ms (Tk is only touched from the main thread).
"""
import threading
import queue
import tkinter as tk
from pathlib import Path
from tkinter import filedialog, messagebox, ttk

from installer import core

PAD = 10
STEPS = ['Sources', 'Maps', 'Options', 'Build', 'Done']
STAGE_LABELS = [('extract', 'Extract maps from the caches'), ('bake', 'Bake art, HUD, menu and world materials'),
                ('audio', 'Bake sound effects and menu music'), ('cook', 'Cook maps for the GBA'), ('make', 'Build the ROM (make)')]


class App:
    def __init__(self, root):
        self.root = root
        self.s = core.load_settings()
        self.report = None
        self.ctx = None
        self.result = None
        self.page = 0
        root.title('HCE+PC GBA - Build from your own backups')
        root.geometry('820x720')
        root.minsize(760, 660)
        style = ttk.Style(root)
        style.theme_use('clam')
        navy='#0a182b';panel='#132840';field='#091321';text='#e0edf9';muted='#9eb8d3';accent='#77ccff'
        root.configure(background=navy)
        style.configure('.',background=navy,foreground=text,font=('Segoe UI',9))
        style.configure('TEntry',fieldbackground=field,foreground=text,insertcolor=text)
        style.configure('TCombobox',fieldbackground=field,foreground=text,arrowcolor=accent)
        style.map('TCombobox',fieldbackground=[('readonly',field)],foreground=[('readonly',text)])
        style.configure('TButton',background=panel,foreground=text,padding=(10,5))
        style.map('TButton',background=[('active','#21466b')],foreground=[('disabled','#6c8298')])
        style.configure('TCheckbutton',background=navy,foreground=text)
        style.map('TCheckbutton',background=[('active',panel)],foreground=[('disabled','#6c8298')])
        style.configure('TNotebook',background=navy)
        style.configure('TNotebook.Tab',background=panel,foreground=muted,padding=(12,7))
        style.map('TNotebook.Tab',background=[('selected','#204568')],foreground=[('selected',text)])
        style.configure('Horizontal.TProgressbar',background=accent,troughcolor=field)
        style.configure('Head.TLabel', font=('Segoe UI', 14, 'bold'))
        style.configure('Sub.TLabel', foreground=muted)
        style.configure('Ok.TLabel', foreground='#80dfb5')
        style.configure('Bad.TLabel', foreground='#ffa598')
        root.option_add('*TCombobox*Listbox.background',field)
        root.option_add('*TCombobox*Listbox.foreground',text)

        self.crumbs = ttk.Label(root, style='Sub.TLabel')
        self.crumbs.pack(fill='x', padx=PAD, pady=(PAD, 0))
        self.body = ttk.Frame(root)
        self.body.pack(fill='both', expand=True, padx=PAD, pady=PAD)
        foot = ttk.Frame(root)
        foot.pack(fill='x', padx=PAD, pady=(0, PAD))
        self.status = ttk.Label(foot, style='Sub.TLabel',wraplength=420)
        self.status.pack(side='left')
        self.next_btn = ttk.Button(foot, text='Next', command=self.next)
        self.next_btn.pack(side='right')
        self.back_btn = ttk.Button(foot, text='Back', command=self.back)
        self.back_btn.pack(side='right', padx=(0, 6))
        self.cancel_btn = ttk.Button(foot, text='Close', command=self.close)
        self.cancel_btn.pack(side='right', padx=(0, 18))

        self.vars = {k: tk.StringVar(value=self.s.get(k, '')) for k in
                     ('xbox_maps', 'pc_v5_maps', 'pc_maps', 'pc_campaign_maps', 'pc_hek_tags', 'invader_definitions', 'invader_tools', 'ffmpeg', 'make', 'blender', 'sd_folder', 'rom_map', 'reference_build')}
        self.sd_copy = tk.BooleanVar(value=bool(self.s.get('sd_copy')))
        self.stage_vars = {k: tk.BooleanVar(value=self.s.get('stages', {}).get(k, True)) for k, _ in STAGE_LABELS}
        self.map_vars = {}
        root.protocol('WM_DELETE_WINDOW', self.close)
        self.show()

    # ------------------------------------------------------------ helpers
    def collect(self):
        for k, v in self.vars.items():
            self.s[k] = v.get().strip()
        self.s['sd_copy'] = self.sd_copy.get()
        self.s['stages'] = {k: v.get() for k, v in self.stage_vars.items()}
        if self.map_vars:
            self.s['maps'] = [n for n, v in self.map_vars.items() if v.get()]
        return self.s

    def clear(self):
        for w in self.body.winfo_children():
            w.destroy()

    def heading(self, title, sub):
        ttk.Label(self.body, text=title, style='Head.TLabel').pack(anchor='w')
        ttk.Label(self.body, text=sub, style='Sub.TLabel', wraplength=700, justify='left').pack(anchor='w', pady=(2, PAD))

    def folder_row(self, parent, key, label, hint, file=False):
        f = ttk.Frame(parent)
        f.pack(fill='x', pady=4)
        ttk.Label(f, text=label, width=24, wraplength=165).pack(side='left')
        e = ttk.Entry(f, textvariable=self.vars[key])
        e.pack(side='left', fill='x', expand=True)

        def browse():
            p = (filedialog.askopenfilename(title=label) if file else filedialog.askdirectory(title=label, mustexist=True))
            if p:
                self.vars[key].set(str(Path(p)))
        ttk.Button(f, text='Browse...', command=browse).pack(side='left', padx=(6, 0))
        ttk.Label(parent, text=hint, style='Sub.TLabel', wraplength=530).pack(anchor='w', padx=(170, 0))

    # ------------------------------------------------------------ pages
    def show(self):
        self.clear()
        self.crumbs.config(text='   >   '.join(('[%s]' % s) if i == self.page else s for i, s in enumerate(STEPS)))
        getattr(self, 'page_' + STEPS[self.page].lower())()
        self.back_btn.state(['!disabled'] if 0 < self.page < 3 else ['disabled'])
        self.next_btn.config(text={2: 'Build', 3: 'Next', 4: 'Finish'}.get(self.page, 'Next'))

    def page_sources(self):
        self.heading('Your backups', 'Point at the map folders of your own game copies. They are only read, never written. '
                     'Nothing derived from them leaves this computer\'s assets-local/ and build/ folders.')
        notebook=ttk.Notebook(self.body);notebook.pack(fill='both',expand=True)
        games=ttk.Frame(notebook,padding=8);tools=ttk.Frame(notebook,padding=8);conversion=ttk.Frame(notebook,padding=8)
        notebook.add(games,text='Game files');notebook.add(tools,text='Build tools and optional files')
        notebook.add(conversion,text='PC conversion tools')
        self.folder_row(games, 'xbox_maps', 'Xbox maps folder', 'ui.map, beavercreek.map and the other Xbox multiplayer maps (cache v5).')
        self.folder_row(games, 'pc_v5_maps', 'Prepared PC v5 (optional)', 'Leave empty to derive local converter inputs from your retail PC folder. Prepared copies remain an advanced fallback.')
        self.folder_row(games, 'pc_maps', 'PC retail files (v7)', 'Your PC install folder or its maps folder, including sounds.map, bitmaps.map and ui.map. Supplies conversion, audio and menu previews.')
        self.folder_row(games, 'pc_campaign_maps', 'Separate campaign folder', 'Leave empty when a50.map and the shared resources are in the PC folder above. Used for the Wraith source assets and audio.')
        ttk.Label(games,text='MCC sources: coming later.',style='Sub.TLabel').pack(anchor='w',pady=(12,0))
        self.folder_row(tools, 'invader_definitions', 'Invader definitions', 'invader/src/tag/hek/definition from an Invader source checkout (tag layouts, read only).')
        self.folder_row(tools, 'make', 'MSYS make', 'make.exe from MSYS; devkitARM must also be installed.', file=True)
        self.folder_row(tools, 'blender', 'Blender', 'blender.exe for reproducible vehicle meshes and sprite rendering. The installer leaves open Blender files alone.', file=True)
        self.folder_row(tools, 'pc_hek_tags', 'PC HEK tags fallback',
                        'Only needed if the PC retail folder lacks ui.map + bitmaps.map: extracted PC HEK tags holding '
                        'ui\\shell\\bitmaps\\mp_map_grafix.bitmap (the six PC map previews).')
        self.folder_row(conversion,'invader_tools','Invader tools folder','External Invader tools: extract, convert, refactor, bludgeon, edit, sound and build. Required when prepared PC v5 copies are omitted.')
        self.folder_row(conversion,'ffmpeg','FFmpeg','ffmpeg.exe decodes retail PC converter audio into private intermediate files.',file=True)
        ttk.Label(conversion,text='Disc/ISO sources: install or extract your owned disc first, then select its maps folder. Direct ISO/XISO reading is not supported yet.',
                  style='Sub.TLabel',wraplength=530).pack(anchor='w',pady=(12,0))
        self.result_box = ttk.Frame(self.body)
        self.result_box.pack(fill='both', expand=True, pady=(PAD, 0))
        self.status.config(text='Next validates the folders.')

    def page_maps(self):
        self.heading('Maps', 'Choose the maps to extract, cook and pack into the ROM (all 19 fit in 32 MB). '
                     'The default map is selected first in Quick Battle and the lobby.')
        grid = ttk.Frame(self.body)
        grid.pack(fill='x')
        chosen = set(self.s.get('maps', []))
        self.map_vars = {}
        for i, (name, display, origin) in enumerate(core.mapcache.MULTIPLAYER):
            m = self.report['maps'].get(name, {})
            ok = m.get('status') == 'ok'
            v = tk.BooleanVar(value=ok and name in chosen)
            self.map_vars[name] = v
            cb = ttk.Checkbutton(grid, text=display, variable=v, width=19)
            cb.grid(row=i % 10, column=(i // 10) * 2, sticky='w', padx=(0, 8), pady=1)
            if not ok:
                cb.state(['disabled'])
            preview = 'preview: %s' % m.get('preview', 'missing')
            ttk.Label(grid, text=('ok' if ok else m.get('status', 'missing')) + ' / ' + preview,
                      style='Ok.TLabel' if ok else 'Bad.TLabel', wraplength=145).grid(row=i % 10, column=(i // 10) * 2 + 1, sticky='w', padx=(0, 16))
        f = ttk.Frame(self.body)
        f.pack(fill='x', pady=PAD)
        ttk.Label(f, text='Default map', width=24).pack(side='left')
        ttk.Combobox(f, textvariable=self.vars['rom_map'], state='readonly', width=20,
                     values=self.report['available']).pack(side='left')
        bf = ttk.Frame(self.body)
        bf.pack(anchor='w')
        ttk.Button(bf, text='All available', command=lambda: [v.set(n in self.report['available']) for n, v in self.map_vars.items()]).pack(side='left')
        ttk.Button(bf, text='Battle Creek only', command=lambda: [v.set(n == 'beavercreek') for n, v in self.map_vars.items()]).pack(side='left', padx=6)
        for w in self.report['warnings']:
            ttk.Label(self.body, text='Note: ' + w, style='Sub.TLabel', wraplength=700).pack(anchor='w', pady=(4, 0))
        self.status.config(text='%d of 19 maps available' % len(self.report['available']))

    def page_options(self):
        self.heading('Options', 'Stages run in order; untick one to reuse its earlier output.')
        for k, label in STAGE_LABELS:
            ttk.Checkbutton(self.body, text=label, variable=self.stage_vars[k]).pack(anchor='w')
        ttk.Separator(self.body).pack(fill='x', pady=PAD)
        self.folder_row(self.body,'reference_build','Tested build (optional)',
                        'Folder with your tested .gba and .elf files. Audio, graphics and game data must match exactly; only the cartridge label/checksum may differ. A mismatch stops completion and SD copying.')
        ttk.Separator(self.body).pack(fill='x', pady=PAD)
        ttk.Checkbutton(self.body, text='Copy the finished ROM to an SD card folder (off by default)', variable=self.sd_copy).pack(anchor='w')
        f = ttk.Frame(self.body)
        f.pack(fill='x', padx=(20, 0))
        self.folder_row(f, 'sd_folder', 'SD folder', 'Each build gets a new filename. Existing files stay in place; the copy is read back and hash-checked.')
        self.status.config(text='Build starts the pipeline.')

    def page_build(self):
        self.heading('Building', 'Extract -> bake -> cook -> make. This takes a while; the log shows each tool\'s output.')
        self.bar = ttk.Progressbar(self.body, mode='determinate', maximum=1)
        self.bar.pack(fill='x')
        self.step_labels = {}
        sf = ttk.Frame(self.body)
        sf.pack(fill='x', pady=6)
        extra=[('prepare','Prepare retail PC converter inputs')] if self.report and self.report.get('normalization') else []
        if self.s['stages'].get('bake',True):extra.append(('preflight','Check source vehicle metadata and combat bindings'))
        verification=[('verify','Compare against the tested build')] if self.s.get('reference_build') else []
        for k, label in extra + STAGE_LABELS + verification + [('sd', 'Copy to SD')]:
            if k in ('prepare','preflight','verify'):
                lbl=ttk.Label(sf,text='   '+label,style='Sub.TLabel');lbl.pack(anchor='w');self.step_labels[k]=(lbl,label)
                continue
            if (k == 'sd' and not self.s.get('sd_copy')) or (k != 'sd' and not self.s['stages'].get(k)):
                continue
            lbl = ttk.Label(sf, text='   ' + label, style='Sub.TLabel')
            lbl.pack(anchor='w')
            self.step_labels[k] = (lbl, label)
        lf = ttk.Frame(self.body)
        lf.pack(fill='both', expand=True)
        self.log = tk.Text(lf, height=12, wrap='none', font=('Consolas', 9), state='disabled',background='#091321',foreground='#e0edf9',insertbackground='#e0edf9')
        sb = ttk.Scrollbar(lf, command=self.log.yview)
        self.log.config(yscrollcommand=sb.set)
        sb.pack(side='right', fill='y')
        self.log.pack(side='left', fill='both', expand=True)
        self.next_btn.state(['disabled'])
        self.cancel_btn.config(text='Cancel')
        self.ctx = core.Context()
        threading.Thread(target=self.work, daemon=True).start()
        self.root.after(80, self.pump)

    def page_done(self):
        r = self.result or {}
        if r.get('rom'):
            self.heading('Done', 'Your ROM is built.')
            for line in ('ROM: %s' % r['rom'], 'Size: %d bytes' % r['bytes'], 'SHA-256: %s' % r['sha256'],
                         'Time: %d s' % r['seconds']):
                ttk.Label(self.body, text=line,wraplength=700).pack(anchor='w')
            if r.get('reference_verification'):
                ttk.Label(self.body,text='Matches the tested build (cartridge label may differ).',style='Ok.TLabel').pack(anchor='w',pady=(6,0))
                ttk.Button(self.body,text='Open verification report folder',command=lambda:core.open_folder(r['reference_verification']['report'])).pack(anchor='w')
            if r.get('sd'):
                ttk.Label(self.body, text='Copied to %s (read back OK)' % r['sd']['path'], style='Ok.TLabel',wraplength=700).pack(anchor='w', pady=(6, 0))
                for m in r['sd']['moved']:
                    ttk.Label(self.body, text='Moved older build to %s' % m, style='Sub.TLabel').pack(anchor='w')
            ttk.Button(self.body, text='Open the ROM folder', command=lambda: core.open_folder(r['rom'])).pack(anchor='w', pady=PAD)
        else:
            self.heading('Finished', 'The selected stages ran; no ROM was built (make was skipped).')
        self.cancel_btn.config(text='Close')

    # ------------------------------------------------------------ worker
    def work(self):
        try:
            self.result = core.build(self.s, self.ctx)
            self.ctx.emit('finished', ok=True)
        except core.Cancelled:
            self.ctx.emit('finished', ok=False, error='Cancelled.')
        except Exception as e:      # reported in the UI, never swallowed
            self.ctx.emit('finished', ok=False, error=str(e))

    def pump(self):
        try:
            while True:
                kind, d = self.ctx.events.get_nowait()
                if kind == 'log':
                    self.log.config(state='normal')
                    self.log.insert('end', d['text'] + '\n')
                    self.log.see('end')
                    self.log.config(state='disabled')
                elif kind == 'progress':
                    self.bar.config(maximum=d['total'], value=d['done'])
                    self.status.config(text='%d of %d tool runs' % (d['done'], d['total']))
                elif kind == 'activity':
                    self.status.config(text='%s | %.0fs elapsed | last output %.0fs ago' %
                                       (d['tool'], d['elapsed'], d['quiet']))
                elif kind == 'step' and d['key'] in self.step_labels:
                    lbl, label = self.step_labels[d['key']]
                    lbl.config(text=('>  ' if d['state'] == 'running' else 'OK ') + label,
                               style='TLabel' if d['state'] == 'running' else 'Ok.TLabel')
                elif kind == 'finished':
                    self.ctx = None
                    self.cancel_btn.config(text='Close')
                    if d['ok']:
                        self.next_btn.state(['!disabled'])
                        self.status.config(text='Finished.')
                    else:
                        self.status.config(text='Stopped: ' + d['error'])
                        messagebox.showerror('Build stopped', d['error'])
                        self.back_btn.state(['!disabled'])
                        self.page = 2
                        self.next_btn.config(text='Build')
                        self.next_btn.state(['!disabled'])
                    return
        except queue.Empty:
            pass
        self.root.after(80, self.pump)

    # ------------------------------------------------------------ navigation
    def next(self):
        if self.page == 0:
            self.collect()
            self.report = core.validate(dict(self.s, sd_copy=False, reference_build=''),selection=False)
            later = ('Choose at least one available map.', 'The default map must be one of the chosen maps.')
            blocking = [e for e in self.report['errors'] if e not in later]
            if blocking:
                messagebox.showerror('Check the folders', '\n\n'.join(blocking))
                return
            if self.s.get('rom_map') not in self.report['available']:
                self.vars['rom_map'].set('beavercreek')
        elif self.page == 1:
            self.collect()
            if not self.s['maps']:
                messagebox.showerror('Maps', 'Choose at least one map.')
                return
            if self.vars['rom_map'].get() not in self.s['maps']:
                messagebox.showerror('Maps', 'The default map must be one of the chosen maps.')
                return
        elif self.page == 2:
            self.collect()
            report = core.validate(self.s)
            if not report['ok']:
                messagebox.showerror('Cannot build yet', '\n\n'.join(report['errors']))
                return
            core.save_settings(self.s)
        elif self.page == 4:
            self.root.destroy()
            return
        self.page += 1
        self.show()

    def back(self):
        if self.ctx is None and self.page > 0:
            self.collect()
            self.page -= 1 if self.page != 3 else 1
            self.show()

    def close(self):
        if self.ctx is not None:
            if messagebox.askyesno('Cancel', 'Stop the build? Finished stages keep their output.'):
                self.ctx.cancel()
            return
        self.root.destroy()


def main():
    root = tk.Tk()
    App(root)
    root.mainloop()
    return 0
