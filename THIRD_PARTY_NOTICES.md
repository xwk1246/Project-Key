# Third-Party Notices and Attribution

Project Key 本體以 **MIT + NO CLAUDE License（MITNC-1.0）**（`SPDX: LicenseRef-MITNC-1.0`）授權發布，詳見 [`LICENSE`](LICENSE)（`Copyright (c) 2026 Project Key contributors`）。

<!-- 設定視窗「關於 → 授權」的內容由 tools/licenses.py 從本檔產生：## 是分組，### 是一個項目，每個項目先列固定欄位。Wiki 的授權頁由 tools/wiki/build.py 直接取自本檔。 -->

## 隨程式安裝

### McBopomofo

- **用途**：輸入引擎與基礎詞庫
- **授權條款**：MIT
- **版本**：[`154a5537`](MCBOPOMOFO_COMMIT)
- **著作權**：Copyright (c) 2011-2026 Mengjuei Hsieh et al.
- **來源**：<https://github.com/openvanilla/McBopomofo>

- macOS、Windows、Linux 與 iOS 各平台建置腳本均依 [`MCBOPOMOFO_COMMIT`](MCBOPOMOFO_COMMIT) 取得 McBopomofo 之核心引擎（`gramambular2`、`Mandarin`、`McBopomofoLM`）並靜態連結進執行檔，詞庫 `data.txt` 隨安裝包發布，並檢附 `McBopomofo-LICENSE.txt`。
- [`tests/corpus/corpus.tsv`](tests/corpus/corpus.tsv) 之 `zhuyin` 欄位係以 McBopomofo 詞庫自動標註後，再行人工複核修正。
- **建置期相容性修補**：Windows 建置腳本（[`platforms/windows/build.ps1`](platforms/windows/build.ps1)）會改寫 `AssociatedPhrasesV2.cpp` 與 `ParselessLM.cpp` 中 `string_view` 迭代器指標宣告（`const auto*` 改為 `auto`）以相容 MSVC；Linux 建置（[`platforms/linux/CMakeLists.txt`](platforms/linux/CMakeLists.txt)）會針對 `McBopomofoLMLib` 加上編譯參數 `-include iterator` 以相容 libc++。

```text
MIT License

Copyright (c) 2011-2026 Mengjuei Hsieh et al.

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

### llama.cpp

- **用途**：本機語音辨識的推論
- **授權條款**：MIT
- **版本**：[`b12283`](LLAMA_RELEASE)
- **著作權**：Copyright (c) 2023-2026 The ggml authors
- **來源**：<https://github.com/ggml-org/llama.cpp>

建置腳本依 [`LLAMA_RELEASE`](LLAMA_RELEASE) 取得原始碼，並靜態連結其 CPU 後端與多模態音訊模組 `mtmd`，用於執行語音辨識推論（`core/engine/speech/SpeechModel.h`）。

```text
MIT License

Copyright (c) 2023-2026 The ggml authors

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

### quirc

- **用途**：螢幕取字（OCR）的本機 QR Code 解碼
- **授權條款**：ISC
- **版本**：`92ebeb54`
- **著作權**：Copyright (C) 2010-2012 Daniel Beer <dlbeer@gmail.com>
- **來源**：<https://github.com/dlbeer/quirc>
- **檔案位置**：`core/engine/ocr/third_party/quirc/`

靜態編譯進共用引擎與 Windows／Linux 螢幕取字輔助程式（`core/engine/ocr/QrDecoder.h`），用於完全離線解碼 QR Code。

```text
ISC License

Copyright (C) 2010-2012 Daniel Beer <dlbeer@gmail.com>

Permission to use, copy, modify, and/or distribute this software for
any purpose with or without fee is hereby granted, provided that the
above copyright notice and this permission notice appear in all
copies.

THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL
WARRANTIES WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED
WARRANTIES OF MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE
AUTHOR BE LIABLE FOR ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL
DAMAGES OR ANY DAMAGES WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR
PROFITS, WHETHER IN AN ACTION OF CONTRACT, NEGLIGENCE OR OTHER
TORTIOUS ACTION, ARISING OUT OF OR IN CONNECTION WITH THE USE OR
PERFORMANCE OF THIS SOFTWARE.
```

### miniaudio

- **用途**：語音輸入時擷取麥克風聲音
- **授權條款**：Unlicense 或 MIT-0
- **版本**：隨 llama.cpp `b12283` 附帶
- **著作權**：David Reid
- **來源**：<https://github.com/mackron/miniaudio>

隨 llama.cpp 一同建置並靜態連結（`core/engine/speech/Microphone.h`）。

```text
This software is available as a choice of the following licenses. Choose
whichever you prefer.

===============================================================================
ALTERNATIVE 1 - Public Domain (www.unlicense.org)
===============================================================================
This is free and unencumbered software released into the public domain.

Anyone is free to copy, modify, publish, use, compile, sell, or distribute this
software, either in source code form or as a compiled binary, for any purpose,
commercial or non-commercial, and by any means.

In jurisdictions that recognize copyright laws, the author or authors of this
software dedicate any and all copyright interest in the software to the public
domain. We make this dedication for the benefit of the public at large and to
the detriment of our heirs and successors. We intend this dedication to be an
overt act of relinquishment in perpetuity of all present and future rights to
this software under copyright law.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN
ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION
WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

For more information, please refer to <http://unlicense.org/>

===============================================================================
ALTERNATIVE 2 - MIT No Attribution
===============================================================================
Copyright 2025 David Reid

Permission is hereby granted, free of charge, to any person obtaining a copy of
this software and associated documentation files (the "Software"), to deal in
the Software without restriction, including without limitation the rights to
use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies
of the Software, and to permit persons to whom the Software is furnished to do
so.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
SOFTWARE.
```

### Sparkle

- **用途**：macOS 版的更新檢查
- **授權條款**：MIT
- **版本**：2.11.0
- **著作權**：Andy Matuschak、Elgato Systems GmbH、Kornel Lesiński 與其他貢獻者
- **來源**：<https://github.com/sparkle-project/Sparkle>

只有 macOS 版的更新服務（XPC）連結 Sparkle。

```text
Copyright (c) 2006-2013 Andy Matuschak.
Copyright (c) 2009-2013 Elgato Systems GmbH.
Copyright (c) 2011-2014 Kornel Lesiński.
Copyright (c) 2015-2017 Mayur Pawashe.
Copyright (c) 2014 C.W. Betts.
Copyright (c) 2014 Petroules Corporation.
Copyright (c) 2014 Big Nerd Ranch.
All rights reserved.

Permission is hereby granted, free of charge, to any person obtaining a copy of
this software and associated documentation files (the "Software"), to deal in
the Software without restriction, including without limitation the rights to
use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of
the Software, and to permit persons to whom the Software is furnished to do so,
subject to the following conditions:

The above copyright notice and this permission notice shall be included in all
copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS
FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR
COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER
IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.

=================
EXTERNAL LICENSES
=================

bspatch.c and bsdiff.c, from bsdiff 4.3 <http://www.daemonology.net/bsdiff/>:

Copyright 2003-2005 Colin Percival
All rights reserved

Redistribution and use in source and binary forms, with or without
modification, are permitted providing that the following conditions
are met:
1. Redistributions of source code must retain the above copyright
   notice, this list of conditions and the following disclaimer.
2. Redistributions in binary form must reproduce the above copyright
   notice, this list of conditions and the following disclaimer in the
   documentation and/or other materials provided with the distribution.

THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR
IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY
DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT,
STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING
IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
POSSIBILITY OF SUCH DAMAGE.

--

sais.c and sais.h, from sais-lite (2010/08/07) <https://sites.google.com/site/yuta256/sais>:

The sais-lite copyright is as follows:

Copyright (c) 2008-2010 Yuta Mori All Rights Reserved.

Permission is hereby granted, free of charge, to any person
obtaining a copy of this software and associated documentation
files (the "Software"), to deal in the Software without
restriction, including without limitation the rights to use,
copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the
Software is furnished to do so, subject to the following
conditions:

The above copyright notice and this permission notice shall be
included in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,
EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES
OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT
HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY,
WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR
OTHER DEALINGS IN THE SOFTWARE.

--

Portable C implementation of Ed25519, from https://github.com/orlp/ed25519

Copyright (c) 2015 Orson Peters <orsonpeters@gmail.com>

This software is provided 'as-is', without any express or implied warranty. In no event will the
authors be held liable for any damages arising from the use of this software.

Permission is granted to anyone to use this software for any purpose, including commercial
applications, and to alter it and redistribute it freely, subject to the following restrictions:

1. The origin of this software must not be misrepresented; you must not claim that you wrote the
   original software. If you use this software in a product, an acknowledgment in the product
   documentation would be appreciated but is not required.

2. Altered source versions must be plainly marked as such, and must not be misrepresented as
   being the original software.

3. This notice may not be removed or altered from any source distribution.

--

SUSignatureVerifier.m:

Copyright (c) 2011 Mark Hamlin.

All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted providing that the following conditions
are met:
1. Redistributions of source code must retain the above copyright
   notice, this list of conditions and the following disclaimer.
2. Redistributions in binary form must reproduce the above copyright
   notice, this list of conditions and the following disclaimer in the
   documentation and/or other materials provided with the distribution.

THIS SOFTWARE IS PROVIDED BY THE AUTHOR ``AS IS'' AND ANY EXPRESS OR
IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED
WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
ARE DISCLAIMED.  IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR ANY
DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT,
STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING
IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE
POSSIBILITY OF SUCH DAMAGE.
```

### Windows App SDK

- **用途**：Windows 11 設定視窗的介面
- **授權條款**：Microsoft 軟體授權條款
- **版本**：2.6.5
- **著作權**：© Microsoft Corporation. All rights reserved.
- **來源**：<https://github.com/microsoft/WindowsAppSDK>

執行環境 Windows App Runtime 由系統提供。

```text
MICROSOFT SOFTWARE LICENSE TERMS
MICROSOFT WINDOWS APP SDK
________________________________________
IF YOU LIVE IN (OR ARE A BUSINESS WITH A PRINCIPAL PLACE OF BUSINESS IN) THE UNITED STATES, PLEASE READ THE “BINDING ARBITRATION AND CLASS ACTION WAIVER” SECTION BELOW. IT AFFECTS HOW DISPUTES ARE RESOLVED.
________________________________________

These license terms are an agreement between you and Microsoft Corporation (or one of its affiliates). They apply to the software named above and any Microsoft services or software updates (except to the extent such services or updates are accompanied by new or additional terms, in which case those different terms apply prospectively and do not alter your or Microsoft’s rights relating to pre-updated software or services). IF YOU COMPLY WITH THESE LICENSE TERMS, YOU HAVE THE RIGHTS BELOW.  BY USING THE SOFTWARE, YOU ACCEPT THESE TERMS.

1. INSTALLATION AND USE RIGHTS.

    a) General. Subject to the terms of this agreement, you may install and use any number of copies of the software to develop and test your applications, solely for use on Windows. When building Generative AI applications follow the guidelines in https://learn.microsoft.com/windows/ai/rai.

    b) Included Microsoft Applications. The software may include other Microsoft applications. These license terms apply to those included applications, if any, unless other license terms are provided with the other Microsoft applications.

    c) Microsoft Platforms. The software may include components from Microsoft Windows. These components are governed by separate agreements and their own product support policies, as described in the license terms found in the installation directory for that component or in the “Licenses” folder accompanying the software.

2. DATA.

    a) Data Collection. The software may collect information about you and your use of the software, and send that to Microsoft. Microsoft may use this information to provide services and improve our products and services. You may opt-out of many of these scenarios, but not all, as described in the product documentation.  There are also some features in the software that may enable you to collect data from users of your applications. If you use these features to enable data collection in your applications, you must comply with applicable law, including providing appropriate notices to users of your applications. You can learn more about data collection and use in the help documentation and the privacy statement at https://aka.ms/privacy. Your use of the software operates as your consent to these practices.

    b) Processing of Personal Data. To the extent Microsoft is a processor or subprocessor of personal data in connection with the software, Microsoft makes the commitments in the European Union General Data Protection Regulation Terms of the Online Services Terms to all customers effective May 25, 2018, at https://docs.microsoft.com/en-us/legal/gdpr.

3. DISTRIBUTABLE CODE. The software may contain code you are permitted to distribute (i.e. make available for third parties) in applications you develop, as described in this Section.

    a) Distribution Rights. The code and test files described below are distributable if included with the software.

        i. Any files that are binplaced with your application by the WindowsAppSDK NuGet package are, by definition, permitted to be redistributed.  This applies to both framework package dependent and self-contained deployments.

        ii. Image Library. You may copy and distribute images, graphics, and animations in the Image Library as described in the software documentation; and

        iii. Third Party Distribution. You may permit distributors of your applications to copy and distribute any of this distributable code you elect to distribute with your applications.

    b) Distribution Requirements. For any code you distribute, you must:

        i. add significant primary functionality to it in your applications;

        ii. require distributors and external end users to agree to terms that protect it and Microsoft at least as much as this agreement; and

        iii. indemnify, defend, and hold harmless Microsoft from any claims, including attorneys’ fees, related to the distribution or use of your applications, except to the extent that any claim is based solely on the unmodified distributable code.

    c) Distribution Restrictions. You may not:

        i. use Microsoft’s trademarks or trade dress in your application in any way that suggests your application comes from or is endorsed by Microsoft; or

        ii. modify or distribute the source code of any distributable code so that any part of it becomes subject to any license that requires that the distributable code, any other part of the software, or any of Microsoft’s other intellectual property be disclosed or distributed in source code form, or that others have the right to modify it.

4. SCOPE OF LICENSE. The software is licensed, not sold. Microsoft reserves all other rights. Unless applicable law gives you more rights despite this limitation, you will not (and have no right to):

    a) work around any technical limitations in the software that only allow you to use it in certain ways;

    b) reverse engineer, decompile or disassemble the software, or otherwise attempt to derive the source code for the software, except and to the extent required by third party licensing terms governing use of certain open source components that may be included in the software;

    c) remove, minimize, block, or modify any notices of Microsoft or its suppliers in the software;

    d) use the software in any way that is against the law or to create or propagate malware; or

    e) share, publish, distribute, or lease the software (except for any distributable code, subject to the terms above), provide the software as a stand-alone offering for others to use, or transfer the software or this agreement to any third party.

5. EXPORT RESTRICTIONS. You must comply with all domestic and international export laws and regulations that apply to the software, which include restrictions on destinations, end users, and end use. For further information on export restrictions, visit https://aka.ms/exporting.

6. SUPPORT SERVICES. Microsoft is not obligated under this agreement to provide any support services for the software. Any support provided is “as is”, “with all faults”, and without warranty of any kind.

7. UPDATES. The software may periodically check for updates, and download and install them for you. You may obtain updates only from Microsoft or authorized sources. Microsoft may need to update your system to provide you with updates. You agree to receive these automatic updates without any additional notice. Updates may not include or support all existing software features, services, or peripheral devices.

8. BINDING ARBITRATION AND CLASS ACTION WAIVER. This Section applies if you live in (or, if a business, your principal place of business is in) the United States.  If you and Microsoft have a dispute, you and Microsoft agree to try for 60 days to resolve it informally. If you and Microsoft can’t, you and Microsoft agree to binding individual arbitration before the American Arbitration Association under the Federal Arbitration Act (“FAA”), and not to sue in court in front of a judge or jury. Instead, a neutral arbitrator will decide. Class action lawsuits, class-wide arbitrations, private attorney-general actions, and any other proceeding where someone acts in a representative capacity are not allowed; nor is combining individual proceedings without the consent of all parties. The complete Arbitration Agreement contains more terms and is at https://aka.ms/arb-agreement-4. You and Microsoft agree to these terms.

9. ENTIRE AGREEMENT. This agreement, and any other terms Microsoft may provide for supplements, updates, or third-party applications, is the entire agreement for the software.

10. APPLICABLE LAW AND PLACE TO RESOLVE DISPUTES. If you acquired the software in the United States or Canada, the laws of the state or province where you live (or, if a business, where your principal place of business is located) govern the interpretation of this agreement, claims for its breach, and all other claims (including consumer protection, unfair competition, and tort claims), regardless of conflict of laws principles, except that the FAA governs everything related to arbitration. If you acquired the software in any other country, its laws apply, except that the FAA governs everything related to arbitration. If U.S. federal jurisdiction exists, you and Microsoft consent to exclusive jurisdiction and venue in the federal court in King County, Washington for all disputes heard in court (excluding arbitration). If not, you and Microsoft consent to exclusive jurisdiction and venue in the Superior Court of King County, Washington for all disputes heard in court (excluding arbitration).

11. CONSUMER RIGHTS; REGIONAL VARIATIONS. This agreement describes certain legal rights. You may have other rights, including consumer rights, under the laws of your state or country. Separate and apart from your relationship with Microsoft, you may also have rights with respect to the party from which you acquired the software. This agreement does not change those other rights if the laws of your state or country do not permit it to do so. For example, if you acquired the software in one of the below regions, or mandatory country law applies, then the following provisions apply to you:

    a) Australia. You have statutory guarantees under the Australian Consumer Law and nothing in this agreement is intended to affect those rights.

    b) Canada. If you acquired this software in Canada, you may stop receiving updates by turning off the automatic update feature, disconnecting your device from the Internet (if and when you re-connect to the Internet, however, the software will resume checking for and installing updates), or uninstalling the software. The product documentation, if any, may also specify how to turn off updates for your specific device or software.

    c) Germany and Austria.

        i. Warranty. The properly licensed software will perform substantially as described in any Microsoft materials that accompany the software. However, Microsoft gives no contractual guarantee in relation to the licensed software.

        ii. Limitation of Liability. In case of intentional conduct, gross negligence, claims based on the Product Liability Act, as well as, in case of death or personal or physical injury, Microsoft is liable according to the statutory law.

        Subject to the foregoing clause ii., Microsoft will only be liable for slight negligence if Microsoft is in breach of such material contractual obligations, the fulfillment of which facilitate the due performance of this agreement, the breach of which would endanger the purpose of this agreement and the compliance with which a party may constantly trust in (so-called "cardinal obligations"). In other cases of slight negligence, Microsoft will not be liable for slight negligence.

12. DISCLAIMER OF WARRANTY. THE SOFTWARE IS LICENSED “AS IS.” YOU BEAR THE RISK OF USING IT. MICROSOFT GIVES NO EXPRESS WARRANTIES, GUARANTEES, OR CONDITIONS. TO THE EXTENT PERMITTED UNDER APPLICABLE LAWS, MICROSOFT EXCLUDES ALL IMPLIED WARRANTIES, INCLUDING MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE, AND NON-INFRINGEMENT.

13. LIMITATION ON AND EXCLUSION OF DAMAGES. IF YOU HAVE ANY BASIS FOR RECOVERING DAMAGES DESPITE THE PRECEDING DISCLAIMER OF WARRANTY, YOU CAN RECOVER FROM MICROSOFT AND ITS SUPPLIERS ONLY DIRECT DAMAGES UP TO U.S. $5.00. YOU CANNOT RECOVER ANY OTHER DAMAGES, INCLUDING CONSEQUENTIAL, LOST PROFITS, SPECIAL, INDIRECT, OR INCIDENTAL DAMAGES.

This limitation applies to (a) anything related to the software, services, content (including code) on third party Internet sites, or third party applications; and (b) claims for breach of contract, warranty, guarantee, or condition; strict liability, negligence, or other tort; or any other claim; in each case to the extent permitted by applicable law.

It also applies even if Microsoft knew or should have known about the possibility of the damages. The above limitation or exclusion may not apply to you because your state, province, or country may not allow the exclusion or limitation of incidental, consequential, or other damages.
```

### Windows Community Toolkit

- **用途**：Windows 11 設定視窗的設定項目控制項
- **授權條款**：MIT
- **版本**：8.2.251219
- **著作權**：© .NET Foundation and Contributors
- **來源**：<https://github.com/CommunityToolkit/Windows>

```text
# Windows Community Toolkit

Copyright © .NET Foundation and Contributors

All rights reserved.

## MIT License (MIT)

Permission is hereby granted, free of charge, to any person obtaining a copy of this software and associated documentation files (the “Software”), to deal in the Software without restriction, including without limitation the rights to use, copy, modify, merge, publish, distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED *AS IS*, WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
```

### Wayland 協定

- **用途**：Linux 版的視窗與輸入法協定
- **授權條款**：MIT
- **檔案位置**：[`platforms/linux/protocols/`](platforms/linux/protocols/)

Linux 建置期由 `wayland-scanner` 產生 C 介面程式碼並連結至 Fcitx5 附加元件。各檔案的著作權人如下，完整聲明載於各 XML 檔案開頭的 `<copyright>` 區段。

| 協定檔案 | 上游來源／模組 | 著作權人 | SPDX 授權 |
|---|---|---|---|
| `alpha-modifier-v1.xml` | `wayland-protocols`（`staging/alpha-modifier`） | `Copyright © 2024 Xaver Hugl` | `MIT` |
| `ext-background-effect-v1.xml` | `wayland-protocols`（`staging/ext-background-effect`） | `Copyright (C) 2015 Martin Gräßlin, 2015 Marco Martin, 2020 Vlad Zahorodnii, 2024 Xaver Hugl` | `MIT` |
| `fractional-scale-v1.xml` | `wayland-protocols`（`staging/fractional-scale`） | `Copyright © 2022 Kenny Levinsen` | `MIT` |
| `input-method-unstable-v1.xml` | `wayland-protocols`（`unstable/input-method`） | `Copyright © 2012, 2013 Intel Corporation` | `MIT` |
| `input-method-unstable-v2.xml` | `wlroots`（`input-method-unstable-v2`） | `Copyright © 2008-2011 Kristian Høgsberg, 2010-2013 Intel Corporation, 2012-2013 Collabora, Ltd., 2015-2016 Jan Arne Petersen, 2017-2018 Red Hat, Inc., 2018 Purism SPC` | `MIT` |
| `viewporter.xml` | `wayland-protocols`（`stable/viewporter`） | `Copyright © 2013-2016 Collabora, Ltd.` | `MIT` |

```text
Permission is hereby granted, free of charge, to any person obtaining a
copy of this software and associated documentation files (the "Software"),
to deal in the Software without restriction, including without limitation
the rights to use, copy, modify, merge, publish, distribute, sublicense,
and/or sell copies of the Software, and to permit persons to whom the
Software is furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice (including the next
paragraph) shall be included in all copies or substantial portions of the
Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.  IN NO EVENT SHALL
THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING
FROM, OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER
DEALINGS IN THE SOFTWARE.

```

### OpenCC 繁簡轉換表

- **用途**：輸出簡體中文時的逐字對照
- **授權條款**：Apache-2.0
- **版本**：1.4.2
- **來源**：<https://github.com/BYVoid/OpenCC>
- **檔案位置**：[`core/data/TSCharacters.txt`](core/data/TSCharacters.txt)
- **授權條文**：[`OPENCC-LICENSE.txt`](core/data/OPENCC-LICENSE.txt)

### Unicode CLDR 與 Emoji 資料

- **用途**：表情符號與中文名稱
- **授權條款**：Unicode-3.0
- **著作權**：Copyright © 2004-2024 Unicode, Inc.
- **來源**：<https://cldr.unicode.org>
- **檔案位置**：[`core/data/emoji.txt`](core/data/emoji.txt)
- **授權條文**：[`EMOJI-NOTICE.txt`](core/data/EMOJI-NOTICE.txt)

由 [`tools/emoji/build-emoji.py`](tools/emoji/build-emoji.py) 依 CLDR 繁體中文註解（`common/annotations/zh_Hant.xml`）與 `emoji-test.txt` 產生。

### SCOWL 英文詞表

- **用途**：判斷所打字母是否為英文
- **授權條款**：SCOWL
- **版本**：2020.12.07（en_US，size 60）
- **著作權**：Copyright 2000-2018 by Kevin Atkinson，及其收錄來源之著作權人
- **來源**：<http://wordlist.aspell.net/>
- **檔案位置**：[`core/data/english-words.txt`](core/data/english-words.txt)
- **授權條文**：[`SCOWL-LICENSE.txt`](core/data/SCOWL-LICENSE.txt)

由 [`tools/english-words/build-english-words.py`](tools/english-words/build-english-words.py) 展開 SCOWL en_US Hunspell 詞典之詞綴產生。SCOWL 為寬鬆授權，須保留著作權與許可聲明；收錄來源另含 public domain 詞表、WordNet 1.6 授權與 Ispell 之 BSD 式授權，條文均載於隨附檔案。

### Mozc 日文詞典資料

- **用途**：日文的單漢字、詞性連接與讀音修正
- **授權條款**：BSD-3-Clause
- **著作權**：Copyright 2010-2018, Google Inc.
- **來源**：<https://github.com/google/mozc/tree/ab464869f9730206a0d79a38490f25a7bc4d727f/src/data/dictionary_oss>

單漢字資料取自 [`single_kanji.tsv`](https://github.com/google/mozc/blob/master/src/data/single_kanji/single_kanji.tsv)，排序後寫成 C++ 字串。連接矩陣、詞性標籤與讀音修正取自 `dictionary_oss`；Project Key 將成本量化、為讀音與詞的組合建立索引，並改寫修正表的格式。

```text
Copyright 2010-2018, Google Inc.
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are
met:

  * Redistributions of source code must retain the above copyright
    notice, this list of conditions and the following disclaimer.
  * Redistributions in binary form must reproduce the above
    copyright notice, this list of conditions and the following disclaimer
    in the documentation and/or other materials provided with the
    distribution.
  * Neither the name of Google Inc. nor the names of its
    contributors may be used to endorse or promote products derived from
    this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
"AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.

```

### JMnedict 日文人名地名詞典

- **用途**：日文的人名、地名候選
- **授權條款**：CC-BY-SA-4.0
- **版本**：2026-12-17
- **著作權**：© Electronic Dictionary Research and Development Group
- **來源**：<https://www.edrdg.org/enamdict/enamdict_doc.html>
- **授權條文**：[`JMNEDICT-NOTICE.txt`](core/data/JMNEDICT-NOTICE.txt)、[`CC-BY-SA-4.0.txt`](LICENSES/CC-BY-SA-4.0.txt)

離線索引保留讀音限制與名稱類別、統一假名、合併重複項目，並略去譯文與條目編號。另見 [EDRDG 的授權說明](https://www.edrdg.org/edrdg/licence.html)。

### 日本郵便番號資料

- **用途**：以郵遞區號輸入日本地址
- **授權條款**：可自由散布
- **來源**：<https://www.post.japanpost.jp/service/search/zipcode/download/utf-zip.html>
- **授權條文**：[`LicenseRef-JapanPost.txt`](LICENSES/LicenseRef-JapanPost.txt)

索引略去讀音、詮釋資料、括號內的限制與重複項目。

### 倉頡五代字碼

- **用途**：以倉頡碼查詢自訂詞
- **授權條款**：可自由散布
- **著作權**：chinesecj.com（倉頡之友‧馬來西亞）、Roy Hiu-yueng Chan、Caius Chance、Yu Yuwei、Wen-Yen Chuang
- **來源**：<https://github.com/mike-fabian/ibus-table-chinese>
- **授權條文**：[`LicenseRef-Cangjie5.txt`](LICENSES/LicenseRef-Cangjie5.txt)

## 詞庫與模型

### 補充詞庫

- **用途**：McBopomofo 基礎詞庫之外的詞
- **授權條款**：LGPL-2.1-or-later
- **檔案位置**：`data.txt`
- **授權條文**：[`LICENSE-LGPL-2.1.txt`](tools/bigram-trainer/LICENSE-LGPL-2.1.txt)

可自由替換或刪除，無須重新編譯主程式；未提供時改用 McBopomofo 基礎詞庫。檔案本身即為可檢視修改之文字原始形式。組成來源：

1. **McBopomofo 基礎詞庫**：`MIT`。
2. **新酷音詞庫（`libchewing-data`）**：`dict/chewing/tsi.csv`，鎖定 commit `c44e81aef24b06f1509f19e1be54c99812d0c43f`（<https://github.com/chewing/libchewing-data>），`Copyright (c) 2025 libchewing Core Team`，`LGPL-2.1-or-later`。
3. **全國路名資料（115 年版）**：路名與鄉鎮市區名，資料提供者：內政部戶政司（<https://data.gov.tw/dataset/35321>），採「政府資料開放授權條款第 1 版」（<https://data.gov.tw/license>）。
4. **訓練語料新詞挖掘**：透過 [`tools/bigram-trainer/mine.cpp`](tools/bigram-trainer/mine.cpp) 與 [`supplement.py`](tools/bigram-trainer/supplement.py) 自訓練文字萃取之高頻新詞。
5. **教育部國語辭典**：《重編國語辭典修訂本》與《國語辭典簡編本》的詞目與注音（不含釋義），中華民國教育部，`CC-BY-ND-3.0-TW`（<https://creativecommons.org/licenses/by-nd/3.0/tw/>）。
6. **中文維基百科**：條目名稱（<https://dumps.wikimedia.org/zhwiki/latest/zhwiki-latest-all-titles-in-ns0.gz>）與字詞轉換組（`Module:CGroup`、`Template:CGroup`）的臺灣用詞，維基百科貢獻者，`CC-BY-SA-4.0`。
7. **Wikidata**：人物與虛構角色名稱（<https://www.wikidata.org>），`CC0-1.0`。
8. **國家教育研究院《樂詞網》**：132 份官方學術與專業領域名詞表（<https://terms.naer.edu.tw>），資料提供者：國家教育研究院，採「政府資料開放授權條款第 1 版」（<https://data.gov.tw/license>）。
9. **使用者回報缺少的詞**：[`tools/bigram-trainer/reported-terms.tsv`](tools/bigram-trainer/reported-terms.tsv)。

### 上下文語言模型

- **用途**：依前後文選字
- **授權條款**：CC-BY-SA-4.0
- **檔案位置**：`bigram.bin`、`chars.bin`、`sentence.bin`、`bidir.bin`
- **授權條文**：[`MODELS-NOTICE.txt`](tools/bigram-trainer/MODELS-NOTICE.txt)、[`CC-BY-SA-4.0.txt`](LICENSES/CC-BY-SA-4.0.txt)

可自由替換或刪除；未提供時改用基礎排序。

僅包含詞雙連／三連統計（`bigram.bin`，約 2.67 億字多領域語料 `min_count=4`）、字元三元組統計（`chars.bin`）、約 4,230 萬參數之字元級 GPT-2 權重（`sentence.bin`；12 層、8 頭、寬度 512、Group-32 對稱 4 位元整數量化 `PKSM0003` 搭配逐列 INT8 詞嵌入，自 120M 教師蒸餾並結合 Gemma 4 E4B 與 Breeze-7B-Instruct-v1_0 之候選評分、量化感知訓練及跨領域正交微調與 WiSE-FT 加權平均）以及約 1.02 億參數之字元級雙向遮罩語言模型權重（`bidir.bin`；16 層、12 頭、寬度 768、Group-32 對稱 4 位元整數量化感知訓練 `PKBM0002`，由 `google-bert/bert-base-chinese` 裁切至 8,726 字詞表後經凍結基底 Llama-Pro 深度擴展至 16 層，並以同批可公開臺灣繁體中文語料結合 `Breeze-7B-Base-v1_0`、`Taiwan-LLM-7B-v2.1-base` 與 `Gemma 4 E4B` 三教師評分及 WiSE-FT 微調），**不含任何原始訓練文本**。

訓練語料來自臺灣繁體中文多源混合語料：`chars.bin` 使用下表無額外標註之基礎語料（約 **1.64 億字**）；`bigram.bin`（約 **2.67 億字**）與神經整句模型（`sentence.bin`、`bidir.bin`）另納入標示「`bigram.bin`、`sentence.bin`、`bidir.bin`」之擴充多領域語料；標示「僅 `sentence.bin`、`bidir.bin`」者只用於神經整句模型，其起始與微調訓練語料連同其餘來源約 **7.8 億字**（含重複採樣）：

| 類別 | 資料集／來源名稱 | 上游來源連結 | 授權條款（SPDX） | 用途與處理說明 |
|---|---|---|---|---|
| **Hugging Face 資料集** | `agentlans/fineweb2-chinese`（`TAIWAN.jsonl.zst`） | <https://huggingface.co/datasets/agentlans/fineweb2-chinese> | `ODC-By-1.0`（涵蓋資料集本身；網頁內容著作權屬原作者） | 臺灣繁體中文網頁文字（衍生自 `HuggingFaceFW/fineweb-2`），為主體語料；已排除新聞與雜誌媒體網站及帶有新聞署名（如「記者…／」、「中央社」）的頁面，以及也出現在這類頁面上的文字行 |
| **Hugging Face 資料集** | `HuggingFaceFW/fineweb-2`（`cmn_Hani` 其中 12 個檔案） | <https://huggingface.co/datasets/HuggingFaceFW/fineweb-2> | `ODC-By-1.0`（涵蓋資料集本身；網頁內容著作權屬原作者），另受 [Common Crawl 使用條款](https://commoncrawl.org/terms-of-use)約束 | `.tw` 網域的臺灣網頁文字，去除簡體頁面與垃圾內容頁面，並與上一列同樣排除新聞頁面；`chars.bin` 用其中約 1,490 萬字，`bigram.bin` 與神經模型依配額納入清洗後 `.tw` 網頁段落 |
| **Hugging Face 資料集** | `twinkle-ai/tw-reasoning-instruct-50k` | <https://huggingface.co/datasets/twinkle-ai/tw-reasoning-instruct-50k> | `MIT` | 臺灣繁體中文問答與推論語料；依資料集說明，推理內容由語言模型生成 |
| **Hugging Face 資料集** | `erhwenkuo/wikinews-zhtw` | <https://huggingface.co/datasets/erhwenkuo/wikinews-zhtw> | `CC-BY-4.0`（2025-01-30 前發表的文章為 `CC-BY-2.5`） | 繁體中文維基新聞（維基新聞貢獻者） |
| **Hugging Face 資料集** | `OpenFormosa/common_voice_25_zh-TW` | <https://huggingface.co/datasets/OpenFormosa/common_voice_25_zh-TW> | `CC0-1.0` | Mozilla Common Voice 25 臺灣華語驗證語句轉錄文字 |
| **Hugging Face 資料集** | `wikimedia/wikipedia`（`20231101.zh` 第一分片） | <https://huggingface.co/datasets/wikimedia/wikipedia> | `CC-BY-SA-4.0` | 維基百科貢獻者；經移除行政區劃模板並以 OpenCC 轉為臺灣正體後限制比重納入 |
| **Hugging Face 模型（改寫與評分）** | `MediaTek-Research/Breeze-7B-Instruct-v1_0` | <https://huggingface.co/MediaTek-Research/Breeze-7B-Instruct-v1_0> | `Apache-2.0` | 聯發創新基地模型；用於將立法院公報段落改寫為臺灣日常口語文本，並為 `sentence.bin` 候選句評分（不隨附模型本體） |
| **政府開放資料** | 立法院公報（資料提供者：立法院） | <https://ppg.ly.gov.tw>（經 [g0v 立法院 API](https://v2.ly.govapi.tw) 取得） | 政府資料開放授權條款第 1 版（與 `CC-BY-4.0` 相容） | 國會議事與近期公報文本，原典及改寫口語文本均有納入 |
| **政府開放資料** | 政府機關的新聞稿與公告（20 個提供機關、48 個資料集，清單見 [`MODELS-NOTICE.txt`](tools/bigram-trainer/MODELS-NOTICE.txt)） | <https://data.gov.tw> | 政府資料開放授權條款第 1 版（與 `CC-BY-4.0` 相容） | 約 2,760 萬字，發布日期在 2026-11-07 之前；任一來源不超過這部分文字的 20% |
| **作者授權語料**（`bigram.bin`、`sentence.bin`、`bidir.bin`） | 毛哥EM資訊密技、`elvismao.com`、中文維基百科 `Template:User_Edit_Mr.` | <https://emtech.cc/>、<https://elvismao.com/zh-Hant/>、<https://zh.wikipedia.org/zh-tw/Template:User_Edit_Mr.> | 作者本人授權用於模型訓練（維基百科條目另採 `CC-BY-SA-4.0`） | 由作者毛哥EM（Elvis Dragon Mao，<https://github.com/elvisdragonmao>）授權納入之現代科技與設計教學語料 |
| **Hugging Face 資料集**（`bigram.bin`、`sentence.bin`、`bidir.bin`） | `wikimedia/wikipedia`（`20231101.zh` 第二、第三分片）與中文維基姊妹計畫（Wikibooks、Wikivoyage、Wikinews） | <https://huggingface.co/datasets/wikimedia/wikipedia>、<https://dumps.wikimedia.org/> | `CC-BY-SA-4.0`（Wikinews 為 `CC-BY-2.5`／`CC-BY-4.0`） | 維基媒體貢獻者；以 OpenCC 轉為臺灣正體 |
| **政府開放資料**（`bigram.bin`、`sentence.bin`、`bidir.bin`） | 《重編國語辭典修訂本》（`dict_revised_2015_20260929`）、《國語辭典簡編本》（`dict_concised_2014_20260929`），中華民國教育部 | <https://language.moe.gov.tw/001/Upload/Files/site_content/M0001/respub/dict_reviseddict_download.html>、<https://language.moe.gov.tw/001/Upload/Files/site_content/M0001/respub/dict_concised_download.html> | `CC-BY-ND-3.0-TW` | 釋義與例句（不含單獨成行的詞目） |
| **字幕語料**（`bigram.bin`、`sentence.bin`、`bidir.bin`） | OPUS OpenSubtitles v2018 繁體中文（`zh_tw`） | <https://opus.nlpl.eu/legacy/OpenSubtitles-v2018.php>，字幕取自 <http://www.opensubtitles.org/> | OPUS 未標示授權；依其要求附上來源連結並引用 P. Lison and J. Tiedemann, 2016, *OpenSubtitles2016: Extracting Large Parallel Corpora from Movie and TV Subtitles*, LREC 2016 | 口語對白，僅保留以常用字為主的句子 |
| **語音轉錄語料**（`bigram.bin`、`sentence.bin`、`bidir.bin`） | YODAS2 臺灣華語語音轉錄（`espnet/yodas2`） | <https://huggingface.co/datasets/espnet/yodas2> | `CC-BY-3.0` | 繁體中文口語轉錄文本，僅保留常用字為主之臺灣正體語句 |
| **開源技術文件**（`bigram.bin`、`sentence.bin`、`bidir.bin`） | 開源軟體與開發者繁體中文技術文件（MDN Web Docs、Python、Rust Book、Godot、VS Code、Chromium、AOSP、Laravel、React、Rails、Elixir School、Astro、Hexo、Node.js、Roslyn、Gitea、tldr、MozTW、McBopomofo） | 見各上游開源專案官方文件站點 | 各專案原有開源或創用 CC 文件授權（`CC-BY-SA-4.0`、`CC-BY-4.0`、`CC-BY-3.0`、`MIT`、`Apache-2.0`、`BSD` 等） | 繁體中文技術教學與說明文本，僅供統計與模型權重訓練，不含原文 |
| **聊天訊息**（`bigram.bin`、`sentence.bin`、`bidir.bin`） | g0v Slack `#rand0m` 頻道 | <https://g0v-slack-archive.g0v.ronny.tw/index/channel/CGU1SLHNH> | `CC0-1.0`（頻道說明） | 標註不釋出的訊息不採用 |
| **例句語料**（僅 `sentence.bin`、`bidir.bin`） | Tatoeba 繁體中文華語例句（`cmn_sentences` 匯出檔） | <https://tatoeba.org> | `CC-BY-2.0-FR` | Tatoeba 貢獻者；日常例句 |
| **程式產生**（僅 `sentence.bin`、`bidir.bin`） | [`tools/lm-trainer/colloquial.py`](tools/lm-trainer/colloquial.py) 寫出的句子 | 本專案 | `LicenseRef-MITNC-1.0` | 的／得／地、在／再等功能詞的口語句型 |
| **Hugging Face 模型（評分）**（僅 `sentence.bin`、`bidir.bin`） | `google/gemma-4-E4B`（Gemma 4 E4B，Google DeepMind） | <https://huggingface.co/google/gemma-4-E4B> | `Apache-2.0`（依模型說明，<https://ai.google.dev/gemma/docs/gemma_4_license>） | 只為候選句評分，作為最後微調目標的一部分；未使用其寫出的文字訓練，模型本身不隨附 |
| **Hugging Face 模型（評分）**（僅 `bidir.bin`） | `MediaTek-Research/Breeze-7B-Base-v1_0`（聯發創新基地） | <https://huggingface.co/MediaTek-Research/Breeze-7B-Base-v1_0> | `Apache-2.0` | 只為 `bidir.bin` 16 層清單蒸餾之候選句評分；未使用其寫出的文字訓練，模型本身不隨附 |
| **Hugging Face 模型（評分）**（僅 `bidir.bin`） | `yentinglin/Taiwan-LLM-7B-v2.1-base` | <https://huggingface.co/yentinglin/Taiwan-LLM-7B-v2.1-base> | `Apache-2.0` | 只為 `bidir.bin` 16 層清單蒸餾之候選句評分；未使用其寫出的文字訓練，模型本身不隨附 |
| **Hugging Face 模型（起始權重）**（僅 `bidir.bin`） | `google-bert/bert-base-chinese` | <https://huggingface.co/google-bert/bert-base-chinese> | `Apache-2.0` | 作為 `bidir.bin` 起始權重，裁切至 Project Key 8,726 字詞表後經 Llama-Pro 12→16 層擴展，以臺灣繁體中文語料微調與 INT4 量化感知訓練 |

### 日文語言模型

- **用途**：日文的假名漢字轉換
- **授權條款**：CC-BY-SA-4.0
- **檔案位置**：[`core/data/japanese-sentence.bin`](core/data/japanese-sentence.bin)
- **授權條文**：[`JAPANESE-SENTENCE-NOTICE.txt`](core/data/JAPANESE-SENTENCE-NOTICE.txt)、[`CC-BY-SA-4.0.txt`](LICENSES/CC-BY-SA-4.0.txt)

以 [`tools/lm-trainer`](tools/lm-trainer/JAPANESE.md) 訓練的字元級 GPT-2（1,280 萬參數；6 層、寬度 384、8 位元整數），不含訓練文本。訓練語料：

| 資料集／來源名稱 | 上游來源連結 | 授權條款（SPDX） | 用途與處理說明 |
|---|---|---|---|
| 日文維基百科 | <https://huggingface.co/datasets/wikimedia/wikipedia> | `CC-BY-SA-4.0` | 第一分片；維基百科貢獻者 |
| 青空文庫 | <https://huggingface.co/datasets/globis-university/aozorabunko-clean> | `CC-BY-4.0` | 現代假名的公共領域作品 |
| 日文維基新聞 | <https://ja.wikinews.org/> | `CC-BY-2.5` | 維基新聞貢獻者 |
| Tatoeba 日文例句 | <https://tatoeba.org> | `CC-BY-2.0-FR` | Tatoeba 貢獻者 |

### 台灣黑熊 BlackBear-ASR

- **用途**：語音輸入，由設定視窗下載
- **授權條款**：Apache-2.0
- **來源**：<https://huggingface.co/OpenFormosa/blackbear-asr>
- **授權條文**：[`Apache-2.0.txt`](LICENSES/Apache-2.0.txt)

以 [`tools/speech-model/convert_blackbear.py`](tools/speech-model/convert_blackbear.py) 轉為 GGUF（語言模型 `Q8_0`、聲學編碼器 `F16`），由本專案的 [`core/engine/speech/BlackBear.cpp`](core/engine/speech/BlackBear.cpp) 以 ggml 推論。語言模型為 [`OpenFormosa/Barbet`](https://github.com/OpenFormosa/Barbet)。下載時一併取得上游 `LICENSE` 與 `NOTICE`。

### Qwen3-ASR 0.6B

- **用途**：語音輸入，由設定視窗下載
- **授權條款**：Apache-2.0
- **來源**：<https://huggingface.co/Qwen/Qwen3-ASR-0.6B>
- **授權條文**：[`Apache-2.0.txt`](LICENSES/Apache-2.0.txt)

經 `llama.cpp` 轉換並量化為 8 位元（`Q8_0`）GGUF（參見 [`ggml-org/Qwen3-ASR-0.6B-GGUF`](https://huggingface.co/ggml-org/Qwen3-ASR-0.6B-GGUF)）。

## 未隨程式安裝

### 系統函式庫

- **用途**：由作業系統或 Linux 發行版提供

- **Linux（Fcitx5 附加元件與設定視窗）**：`Fcitx5`（`Core`、`Utils`、`Module::DBus`、`Module::Wayland`、`Module::Notifications`）、`XCB`／`xcb-xkb`、`Cairo`／`Pango`、`wayland-client`、`GLib/GIO`、`Qt 5`／`Qt 6`（`Widgets`、`DBus`、`Network`），以及選用之 `libadwaita-1`、`libsoup-3.0` 與 `json-glib-1.0`（GTK 設定視窗）。
- **macOS／iOS**：作業系統內建框架（`InputMethodKit`、`Cocoa`、`Accelerate`、`UIKit` 等）。

### 選字評測工具

- **用途**：比較選字正確率的基準引擎

| 元件 | 上游來源 | SPDX 授權 | 用途 |
|---|---|---|---|
| `librime` | <https://github.com/rime/librime> | `BSD-3-Clause` | 選字評測基準引擎 |
| `rime-prelude`、`rime-essay`、`rime-bopomofo`、`rime-terra-pinyin` | <https://github.com/rime> | `LGPL-3.0-or-later` | RIME 注音方案與詞庫 |
| `OpenCC` 資料 | <https://github.com/BYVoid/OpenCC> | `Apache-2.0` | RIME 臺灣正體轉換 |
| `libchewing` | <https://github.com/chewing/libchewing> | `LGPL-2.1-or-later` | 新酷音評測基準引擎 |
| `McBopomofo` | <https://github.com/openvanilla/McBopomofo> | `MIT` | McBopomofo 評測基準引擎 |

### 訓練與建置工具

- **用途**：在本機訓練模型、處理資料與建置

| 元件 | 上游來源 | SPDX 授權 | 用途 |
|---|---|---|---|
| `Apache Arrow / pyarrow` | <https://arrow.apache.org> | `Apache-2.0` | 讀取 Parquet 格式語料（維基百科、維基新聞、問答語料） |
| `python-zstandard` | <https://github.com/indygreg/python-zstandard> | `BSD-3-Clause` | 解壓縮 `fineweb2-chinese`（`.jsonl.zst`） |
| `PyTorch` | <https://pytorch.org> | `BSD-3-Clause` | `tools/lm-trainer/train.py` GPU 訓練 |
| `Hugging Face Transformers` | <https://github.com/huggingface/transformers> | `Apache-2.0` | GPT-2 架構定義與詞元化（`BertTokenizerFast`、`GPT2LMHeadModel`） |
| `OpenCC` | <https://github.com/BYVoid/OpenCC> | `Apache-2.0` | 簡轉臺灣正體前處理（`train.sh`、`tw_conv_guard.py`） |
| `Microsoft.Windows.SDK.BuildTools` | <https://www.nuget.org/packages/Microsoft.Windows.SDK.BuildTools> | Microsoft Software License Terms | Windows 建置期工具（`10.0.28000.2957`） |

## 商標聲明

`macOS`、`iOS` 為 Apple Inc. 之註冊商標；`Windows` 為 Microsoft Corporation 之註冊商標；`Linux` 為 Linus Torvalds 之註冊商標。Project Key 與上述公司或商標權人無任何隸屬或贊助關係，文中提及僅用於說明相容平台。

## 維護規則

- **新增或變更隨附元件**：日後若將「未隨程式安裝」所列之任何元件改為隨專案原始碼或二進位發行版散布，必須將對應著作權與授權聲明移至前兩組，並檢附完整授權條文；所有 `LGPL` 元件亦須保持執行期可替換或提供對應目的碼／重新連結手段。
