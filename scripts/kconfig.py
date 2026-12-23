#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright (c) Bao Project and Contributors. All rights reserved.

"""Bao Kconfig helper.

seed: create the build's .config (KCONFIG_CONFIG) by layering the platform
      defconfig, then the VM config folder defconfig, then the fragments on
      top, then Kconfig defaults for the rest, always pinning the platform
      given in BAO_PLATFORM.
sync: merge the fragments into .config, seed it again when its platform or
      VM configuration changed, re-resolve it against the Kconfig tree and,
      when asked to, generate the make fragment (auto.conf) and C header
      (autoconf.h) consumed by the build.
list: print every visible option with its value and which layer decided it
      (default/platform/config/fragment/modified), plus the fixed platform
      facts.
menuconfig: run the interactive frontend on the build's .config.
"""

import argparse
import os
import re
import sys

import kconfiglib

# The menuconfig frontend is extended through kconfiglib internals, so only
# the release those were written against is accepted
KCONFIGLIB_VERSION = (14, 1, 0)


def platform_symbol(kconf, platform):
    name = 'PLAT_' + platform.upper().replace('-', '_')
    sym = kconf.syms.get(name)
    if sym is None:
        sys.exit(f'kconfig: platform {platform} has no {name} symbol')
    return sym


def check_pin(kconf):
    if kconf.syms['PLATFORM_PINNED'].tri_value == 2:
        pinned = kconf.syms['PLATFORM_PINNED_VALUE'].str_value
        if kconf.syms['PLATFORM'].str_value != pinned:
            sys.exit(f'kconfig: this build directory is pinned to platform '
                     f'{pinned}; restore it in the .config or remove the '
                     'build directory to reconfigure')


def apply_config_src(kconf, src):
    if not kconf.syms['CONFIG_SRC'].visibility and \
            kconf.syms['CONFIG_SRC'].str_value != src:
        sys.exit('kconfig: the VM configuration is pinned to '
                 f"{kconf.syms['CONFIG_SRC'].str_value}; remove the build "
                 'directory to reconfigure')
    kconf.syms['CONFIG_SRC'].set_value(src)


def write_build_pin(kconf, pin_platform, pin_config):
    path = os.environ.get('BAO_BUILD_PIN')
    if not (pin_platform or pin_config) or path == '/dev/null' or \
            os.path.exists(path):
        return
    src = kconf.syms['CONFIG_SRC'].str_value
    with open(path, 'w') as f:
        f.write('## Pins recorded from the classic PLATFORM=/CONFIG= build\n'
                '## arguments; removing the build directory drops them\n')
        if pin_platform:
            f.write('\nconfig PLATFORM_PINNED\n\tdefault y\n\n'
                    'config PLATFORM_PINNED_VALUE\n'
                    f'\tdefault "{kconf.syms["PLATFORM"].str_value}"\n')
        if pin_config and src:
            f.write('\nconfig CONFIG_PINNED\n\tdefault y\n\n'
                    f'config CONFIG_SRC\n\tdefault "{src}"\n')
            repo = kconf.syms['CONFIG_REPO'].str_value
            if repo:
                f.write(f'\nconfig CONFIG_REPO\n\tdefault "{repo}"\n')


def check_platform(kconf, platform):
    configured = kconf.syms['PLATFORM'].str_value
    if configured != platform:
        sys.exit(f'kconfig: .config is for platform {configured} but the '
                 f'build targets {platform}; remove the build directory to '
                 'reconfigure')


PIN_SYMS = ('PLATFORM_PINNED', 'CONFIG_PINNED', 'PLATFORM_PINNED_VALUE')


def emitted_syms(kconf):
    # Artifacts expose facts and values, not choice selector symbols or the
    # build pin machinery; the platform identity symbol is the exception as
    # code gates on it
    for sym in kconf.unique_defined_syms:
        if sym.choice and not sym.name.startswith('PLAT_'):
            continue
        if sym.name in PIN_SYMS:
            continue
        yield sym


def sym_value(sym):
    value = sym.str_value
    if sym.orig_type is kconfiglib.HEX and value and \
            not value.lower().startswith('0x'):
        value = '0x' + value
    return value


def write_auto_conf(kconf, path):
    with open(path, 'w') as f:
        for sym in emitted_syms(kconf):
            if sym.orig_type in (kconfiglib.BOOL, kconfiglib.TRISTATE):
                if sym.tri_value > 0:
                    f.write(f'CONFIG_{sym.name}=y\n')
            elif sym.str_value:
                # An unescaped # would start a make comment
                value = sym_value(sym).replace('#', '\\#')
                f.write(f'CONFIG_{sym.name}={value}\n')


def write_auto_conf_header(kconf, path):
    with open(path, 'w') as f:
        for sym in emitted_syms(kconf):
            # The configuration lookup is a build input consumed by make,
            # not by code
            if sym.name in ('CONFIG_SRC', 'CONFIG_REPO'):
                continue
            if sym.orig_type in (kconfiglib.BOOL, kconfiglib.TRISTATE):
                if sym.tri_value > 0:
                    f.write(f'#define CONFIG_{sym.name} 1\n')
            elif sym.orig_type is kconfiglib.STRING:
                if sym.str_value:
                    f.write(f'#define CONFIG_{sym.name} "{sym.str_value}"\n')
            elif sym.str_value:
                f.write(f'#define CONFIG_{sym.name} {sym_value(sym)}\n')


def check_warnings(kconf):
    if kconf.warnings:
        for warning in kconf.warnings:
            print(warning, file=sys.stderr)
        sys.exit('kconfig: invalid configuration input')
    for sym in kconf.unique_defined_syms:
        if sym.user_value is None or sym.visibility or sym.name in PIN_SYMS:
            continue
        if sym.orig_type in (kconfiglib.BOOL, kconfiglib.TRISTATE):
            mismatch = sym.user_value != sym.tri_value
        else:
            mismatch = sym.user_value != sym.str_value
        if mismatch:
            if sym.name == 'CONFIG_SRC':
                sys.exit('kconfig: the VM configuration is pinned for this '
                         'build directory; restore it in the .config or '
                         'remove the build directory to reconfigure')
            sys.exit(f'kconfig: CONFIG_{sym.name} is fixed by the platform '
                     'selection and cannot be set in a defconfig')


def defconfig_keys(path):
    keys = set()
    for line in open(path):
        m = re.match(r'# CONFIG_([A-Za-z0-9_]+) is not set$|'
                     r'CONFIG_([A-Za-z0-9_]+)=', line)
        if m:
            keys.add(m.group(1) or m.group(2))
    return keys


def load_layers(kconf, paths, replace=False):
    # A later layer overriding an earlier one is the point of layering,
    # not a suspect double assignment
    kconf.warn_assign_override = False
    kconf.warn_assign_redun = False
    for path in paths:
        kconf.load_config(path, replace=replace)
        replace = False


def check_defconfig_platform(kconf, platform):
    selected = kconf.named_choices['PLATFORM_SEL'].user_selection
    if selected and selected is not platform_symbol(kconf, platform):
        sys.exit('kconfig: a defconfig or fragment selects '
                 f'CONFIG_{selected.name} but the build targets {platform}')


def seed_file():
    config = os.environ.get('KCONFIG_CONFIG', '.config')
    return os.path.join(os.path.dirname(config), '.seed')


def load_seed(kconf, platform, defconfigs, config_src, config_repo):
    kconf.unset_values()
    load_layers(kconf, defconfigs, replace=True)
    check_defconfig_platform(kconf, platform)
    platform_symbol(kconf, platform).set_value(2)
    if config_src:
        apply_config_src(kconf, config_src)
    if config_repo:
        kconf.syms['CONFIG_REPO'].set_value(config_repo)
    check_warnings(kconf)
    check_platform(kconf, platform)
    check_pin(kconf)
    # The seed is kept next to the .config: what differs from it are the
    # changes made since
    kconf.write_config(seed_file(), save_old=False)


def seed_identity(kconf):
    return [kconf.syms[name].str_value
            for name in ('PLATFORM', 'CONFIG_SRC', 'CONFIG_REPO')]


def seed_defconfigs(platform, src, repo):
    # Mirrors the Makefile lookup: only folder configurations, named in the
    # repository or given by path, carry a defconfig
    srctree = os.environ.get('srctree', '.')
    repo = repo or os.path.join(srctree, 'configs')
    paths = [os.path.join(srctree, 'src/platform', platform, 'defconfig')]
    if src and '/' in src:
        paths.append(os.path.join(src, 'defconfig'))
    elif src and not os.path.isfile(os.path.join(repo, src + '.c')):
        paths.append(os.path.join(repo, src, 'defconfig'))
    return [path for path in paths if os.path.isfile(path)]


def seed_changes(kconf):
    # The options changed since the .config was seeded, when its platform or
    # VM configuration is no longer the one it was seeded for
    if not os.path.exists(seed_file()):
        return None
    old = load_kconfig()
    old.load_config(seed_file())
    if seed_identity(old) == seed_identity(kconf):
        return None
    # Compared under the new platform, so that what Kconfig derives from it
    # does not count as a change
    platform_symbol(old, kconf.syms['PLATFORM'].str_value).set_value(2)
    return [(sym, sym.str_value) for sym in kconf.unique_defined_syms
            if sym.nodes[0].prompt and
            sym.choice is not kconf.named_choices['PLATFORM_SEL'] and
            sym.name not in ('CONFIG_SRC', 'CONFIG_REPO') and
            sym.str_value != old.syms[sym.name].str_value]


def reseed(kconf, keep=True):
    # A .config moved to another platform or VM configuration is seeded
    # again for the new pair, keeping the changes that still apply
    changes = seed_changes(kconf)
    if changes is None:
        return
    platform, src, repo = seed_identity(kconf)
    load_seed(kconf, platform, seed_defconfigs(platform, src, repo), src, repo)
    if keep:
        for sym, value in changes:
            sym.set_value(value)
        for sym, _ in changes:
            if not sym.visibility:
                sym.unset_value()


def load_kconfig():
    kconf = kconfiglib.Kconfig(os.environ.get('KCONFIG_ROOT', 'Kconfig'),
                               suppress_traceback=True)
    kconf.warn_assign_undef = True
    return kconf


def list_options(kconf, platform, plat_file, cfg_file, fragments, config_src):
    plat_keys = defconfig_keys(plat_file) if plat_file else set()
    cfg_keys = defconfig_keys(cfg_file) if cfg_file else set()
    frag_keys = set().union(*map(defconfig_keys, fragments))
    load_layers(kconf, [f for f in (plat_file, cfg_file) if f] + fragments)
    platform_symbol(kconf, platform).set_value(2)
    if config_src:
        kconf.syms['CONFIG_SRC'].set_value(config_src)
        cfg_keys.add('CONFIG_SRC')
    expected = {sym.name: sym.str_value for sym in kconf.unique_defined_syms}
    if os.path.exists(os.environ.get('KCONFIG_CONFIG', '.config')):
        kconf.load_config()
    for sym in kconf.unique_defined_syms:
        node = sym.nodes[0]
        if sym.choice or not node.prompt or not sym.visibility:
            continue
        if sym.str_value != expected.get(sym.name):
            source = 'modified'
        elif sym.name in frag_keys:
            source = 'fragment'
        elif sym.name in cfg_keys:
            source = 'config'
        elif sym.name in plat_keys:
            source = 'platform'
        else:
            source = 'default'
        default = (kconfiglib.expr_str(sym.defaults[0][0]) if sym.defaults
                   else '-')
        help_text = (node.help or '').strip().split('\n')[0]
        print(f'CONFIG_{sym.name:<21} {kconfiglib.TYPE_TO_STR[sym.orig_type]:<5} '
              f'{sym.str_value:<8} (default {default}) [{source}] {help_text}')
    for sym in kconf.unique_defined_syms:
        if sym.orig_type is kconfiglib.STRING and sym.str_value and \
                not sym.visibility and sym.name not in PIN_SYMS:
            print(f'CONFIG_{sym.name:<21} fixed {sym.str_value}')


def peek_platform():
    # O= builds carry the platform in the .config rather than the environment
    if not os.path.exists(os.environ.get('KCONFIG_CONFIG', '.config')):
        sys.exit('kconfig: no .config yet; seed one with a '
                 '<platform>_defconfig target first')
    peek = kconfiglib.Kconfig(os.environ.get('KCONFIG_ROOT', 'Kconfig'),
                              suppress_traceback=True)
    peek.load_config()
    return peek.syms['PLATFORM'].str_value


def run_menuconfig():
    import menuconfig

    node_str = menuconfig._node_str
    change_node = menuconfig._change_node

    def pinned(item):
        return menuconfig._kconf.syms['PLATFORM_PINNED'].tri_value == 2 and \
            isinstance(item, kconfiglib.Symbol) and \
            item.choice is menuconfig._kconf.named_choices.get('PLATFORM_SEL')

    def pin_aware_change_node(node):
        # The platform of a pinned build directory cannot be switched
        return True if pinned(node.item) else change_node(node)

    def blank_aware_node_str(node):
        # Empty comments separate option and fact blocks in the menu view
        if node.item is kconfiglib.COMMENT and not node.prompt[0]:
            return ''
        text = node_str(node)
        # Tag only the pinned platform itself and the choice heading, not
        # every (unselectable) alternative
        item = node.item
        if menuconfig._kconf.syms['PLATFORM_PINNED'].tri_value == 2 and \
                (item is menuconfig._kconf.named_choices.get('PLATFORM_SEL') or
                 (pinned(item) and item.tri_value == 2)):
            text += ' (pinned)'
        # @SYM@ placeholders in comments display the resolved symbol value
        return re.sub(r'@([A-Z0-9_]+)@',
                      lambda m: menuconfig._kconf.syms[m.group(1)].str_value,
                      text)

    menuconfig._node_str = blank_aware_node_str
    menuconfig._change_node = pin_aware_change_node
    sys.argv = [sys.argv[0], os.environ.get('KCONFIG_ROOT', 'Kconfig')]
    menuconfig._main()

    # The next sync seeds a .config moved to another platform or VM
    # configuration again; only here can the changes be dropped instead
    if not os.path.exists(os.environ.get('KCONFIG_CONFIG', '.config')):
        return
    kconf = load_kconfig()
    kconf.load_config()
    changes = seed_changes(kconf)
    if changes and sys.stdin.isatty():
        print('\nThe platform or VM configuration changed: the configuration '
              'is seeded again\nfrom the new defconfigs. Options changed '
              'since the previous seed:\n')
        for sym, value in changes:
            if not (sym.choice and value == 'n'):
                print(f'  CONFIG_{sym.name}={value}')
        answer = input('\nKeep them on top of the new defconfigs? [Y/n] ')
        if answer.strip().lower() in ('n', 'no'):
            reseed(kconf, keep=False)
            kconf.write_config()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('command', choices=['seed', 'sync', 'list', 'menuconfig'])
    parser.add_argument('--platform-defconfig')
    parser.add_argument('--config-defconfig')
    parser.add_argument('--fragment', action='append', default=[])
    parser.add_argument('--config-src')
    parser.add_argument('--config-repo')
    parser.add_argument('--pin-platform', action='store_true')
    parser.add_argument('--pin-config', action='store_true')
    parser.add_argument('--auto-conf')
    parser.add_argument('--auto-header')
    args = parser.parse_args()

    if kconfiglib.VERSION != KCONFIGLIB_VERSION:
        sys.exit('kconfig: kconfiglib ' +
                 '.'.join(map(str, KCONFIGLIB_VERSION)) + ' is required')

    for fragment in args.fragment:
        if not os.path.isfile(fragment):
            sys.exit(f'kconfig: fragment {fragment} not found')

    os.environ.setdefault('BAO_BUILD_PIN', '/dev/null')
    platform = os.environ.get('BAO_PLATFORM')
    if not platform and args.command == 'seed':
        sys.exit('kconfig: BAO_PLATFORM not set')

    if args.command == 'menuconfig':
        run_menuconfig()
        return

    kconf = load_kconfig()

    if args.command == 'seed':
        load_seed(kconf, platform, [f for f in (args.platform_defconfig,
                                                args.config_defconfig) if f],
                  args.config_src, args.config_repo)
        load_layers(kconf, args.fragment)
        check_defconfig_platform(kconf, platform)
        check_warnings(kconf)
        kconf.write_config()
        write_build_pin(kconf, args.pin_platform, args.pin_config)
    elif args.command == 'sync':
        kconf.load_config()
        configured = kconf.syms['PLATFORM'].str_value
        load_layers(kconf, args.fragment)
        if args.fragment:
            check_defconfig_platform(kconf, configured)
        reseed(kconf)
        check_warnings(kconf)
        if platform:
            check_platform(kconf, platform)
        check_pin(kconf)
        kconf.write_config()
        if args.auto_conf:
            write_auto_conf_header(kconf, args.auto_header)
            write_auto_conf(kconf, args.auto_conf)
    else:
        if not platform:
            platform = peek_platform()
        list_options(kconf, platform, args.platform_defconfig,
                     args.config_defconfig, args.fragment, args.config_src)


if __name__ == '__main__':
    main()
