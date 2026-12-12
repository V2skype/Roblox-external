p = 'src/config.cpp'
s = open(p, 'r', encoding='utf-8').read().replace('\r\n', '\n')

old = '        } else if (key == "fly_speed") {\n' \
      '            try { flySpeed = std::clamp(std::stof(value), 1.0f, 1000.0f); } catch (...) {}\n'
new = old + '        } else if (key == "hide_self") {\n' \
            '            hideSelfEnabled = ParseBool(value);\n' \
            '        } else if (key == "hide_self_with_fly") {\n' \
            '            hideSelfWithFly = ParseBool(value);\n'
assert old in s, 'fly_speed parse not found'
assert 'key == "hide_self"' not in s
s = s.replace(old, new)

old2 = '        } else if (key == "aim_hit_chance") {\n' \
       '            try { aimHitChance = std::clamp(std::stoi(value, nullptr, 0), 1, 100); } catch (...) {}\n'
new2 = old2 + '        } else if (key == "silent_method") {\n' \
             '            try { silentMethod = std::clamp(std::stoi(value, nullptr, 0), 0, 1); } catch (...) {}\n'
assert old2 in s, 'aim_hit_chance parse not found'
s = s.replace(old2, new2)

open(p, 'w', encoding='utf-8', newline='\r\n').write(s)
print('saved')
