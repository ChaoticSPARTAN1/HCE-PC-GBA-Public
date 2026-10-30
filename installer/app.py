"""Tk wizard for the owned-media installer: Sources -> Maps -> Options -> Build -> Done.

The worker thread runs installer.core.build and posts events to a queue; the Tk
loop drains it every 80 ms (Tk is only touched from the main thread).
"""
import threading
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
        root.geometry('760x620')
        root.minsize(680, 500)
        style = ttk.Style(root)
        if 'vista' in style.theme_names():
            style.theme_use('vista')
        style.configure('Head.TLabel', font=('Segoe UI', 14, 'bold'))
        style.configure('Sub.TLabel', foreground='#555')
        style.configure('Ok.TLabel', foreground='#1a7f37')
        style.configure('Bad.TLabel', foreground='#b42318')

        self.crumbs = ttk.Label(root, style='Sub.TLabel')
        self.crumbs.pack(fill='x', padx=PAD, pady=(PAD, 0))
        self.body = ttk.Frame(root)
        self.body.pack(fill='both', expand=True, padx=PAD, pady=PAD)
        foot = ttk.Frame(root)
        foot.pack(fill='x', padx=PAD, pady=(0, PAD))
        self.status = ttk.Label(foot, style='Sub.TLabel')
        self.status.pack(side='left')
        self.next_btn = ttk.Button(foot, text='Next', command=self.next)
        self.next_btn.pack(side='right')
        self.back_btn = ttk.Button(foot, text='Back', command=self.back)
        self.back_btn.pack(side='right', padx=(0, 6))
        self.cancel_btn = ttk.Button(foot, text='Close', command=self.close)
        self.cancel_btn.pack(side='right', padx=(0, 18))

        self.vars = {k: tk.StringVar(value=self.s.get(k, '')) for k in
                     ('xbox_maps', 'pc_v5_maps', 'pc_maps', 'pc_hek_tags', 'invader_definitions', 'make', 'sd_folder', 'rom_map')}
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
        ttk.Label(parent, text=hint, style='Sub.TLabel', wraplength=700).pack(anchor='w', padx=(170, 0))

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
        self.folder_row(self.body, 'xbox_maps', 'Xbox maps folder', 'Required: ui.map, beavercreek.map and the other Xbox multiplayer maps (cache v5).')
        self.folder_row(self.body, 'pc_v5_maps', 'PC maps (v5 copies)', 'Optional: Invader-normalized v5 copies of the six PC maps (also fuel rod / flamethrower art).')
        self.folder_row(self.body, 'pc_maps', 'PC retail maps (v7)', 'Optional: your retail PC maps folder. Used for the fuel rod gun '
                        'sounds and, from ui.map + bitmaps.map, the menu previews of the six PC maps.')
        self.folder_row(self.body, 'invader_definitions', 'Invader definitions', 'Required: invader/src/tag/hek/definition from an Invader source checkout (tag layouts, read only).')
        self.folder_row(self.body, 'make', 'MSYS make', 'Required to build: C:\\msys64\\usr\\bin\\make.exe (devkitARM must be installed).', file=True)
        ttk.Label(self.body, text='Advanced', style='Sub.TLabel').pack(anchor='w', pady=(6, 0))
        self.folder_row(self.body, 'pc_hek_tags', 'PC HEK tags folder (optional fallback)',
                        'Only needed if the PC retail folder lacks ui.map + bitmaps.map: extracted PC HEK tags holding '
                        'ui\\shell\\bitmaps\\mp_map_grafix.bitmap (the six PC map previews).')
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
            cb = ttk.Checkbutton(grid, text='%s  (%s)' % (display, name), variable=v)
            cb.grid(row=i % 10, column=(i // 10) * 2, sticky='w', padx=(0, 8), pady=1)
            if not ok:
                cb.state(['disabled'])
            preview = 'preview: %s' % m.get('preview', 'missing')
            ttk.Label(grid, text=('ok' if ok else m.get('status', 'missing')) + ' / ' + preview,
                      style='Ok.TLabel' if ok else 'Bad.TLabel', wraplength=200).grid(row=i % 10, column=(i // 10) * 2 + 1, sticky='w', padx=(0, 24))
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
        ttk.Checkbutton(self.body, text='Copy the finished ROM to an SD card folder (off by default)', variable=self.sd_copy).pack(anchor='w')
        f = ttk.Frame(self.body)
        f.pack(fill='x', padx=(20, 0))
        self.folder_row(f, 'sd_folder', 'SD folder', 'Older HCE-PC-GBA-*.gba builds there move into "%s" first; '
                        'the copy is read back and hash-checked.' % core.BACKUP_DIR)
        self.status.config(text='Build starts the pipeline.')

    def page_build(self):
        self.heading('Building', 'Extract -> bake -> cook -> make. This takes a while; the log shows each tool\'s output.')
        self.bar = ttk.Progressbar(self.body, mode='determinate', maximum=1)
        self.bar.pack(fill='x')
        self.step_labels = {}
        sf = ttk.Frame(self.body)
        sf.pack(fill='x', pady=6)
        for k, label in STAGE_LABELS + [('sd', 'Copy to SD')]:
            if (k == 'sd' and not self.s.get('sd_copy')) or (k != 'sd' and not self.s['stages'].get(k)):
                continue
            lbl = ttk.Label(sf, text='   ' + label, style='Sub.TLabel')
            lbl.pack(anchor='w')
            self.step_labels[k] = (lbl, label)
        lf = ttk.Frame(self.body)
        lf.pack(fill='both', expand=True)
        self.log = tk.Text(lf, height=12, wrap='none', font=('Consolas', 9), state='disabled')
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
                ttk.Label(self.body, text=line).pack(anchor='w')
            if r.get('sd'):
                ttk.Label(self.body, text='Copied to %s (read back OK)' % r['sd']['path'], style='Ok.TLabel').pack(anchor='w', pady=(6, 0))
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
        except Exception:
            pass
        self.root.after(80, self.pump)

    # ------------------------------------------------------------ navigation
    def next(self):
        if self.page == 0:
            self.collect()
            self.report = core.validate(dict(self.s, sd_copy=False))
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
