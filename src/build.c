/*
 * Build system for Cake C Compiler
 *
 * WINDOWS
 *   cl -DTEST build.c && build
 *   Debugging: cl /Zi build.c && devenv /DebugExe build.exe
 *
 * LINUX/MACOS
 *   gcc build.c -o build && ./build
 *   ./build fast             (only compile the IDE)
 *   ./build full             (build everything with -DTEST, but do not run tests)
 *   ./build test             (same as full, and run the tests afterwards)
 *   ./build debug            (debug build: no optimization, debug runtime)
 *   ./build fast debug test  (flags combine freely)
 *   ./build -help            (show the options)
 *   ./build -no-ide          (do not compile the IDE)
 *   ./build -cflags "-O3 -march=native"  (extra flags for cake and the IDE)
 *   ./build test -cake-headers (cake runs with its bundled headers: self
 *                             analysis, cake89 bootstrap and the test suites)
 *
 * CATALINA
 *   gcc build.c -D__CATALINA__ -o build && ./build -no-ide
 *
 */

#include "build.h"
#include "version.h"
#include <sys/stat.h>
#include <ctype.h>


 /*
     ---------------------------------------------------------------------------
     Source file lists
     ---------------------------------------------------------------------------
 */

#define CAKE_LIB_SOURCE_FILES \
    " json.c "                \
    " token.c "               \
    " fp_to_string.c "        \
    " hashmap.c "             \
    " console.c "             \
    " tokenizer.c "           \
    " osstream.c "            \
    " fs.c "                  \
    " options.c "             \
    " integer128.c "        \
    " object.c "              \
    " expressions.c "         \
    " pre_expressions.c "     \
    " parser.c "              \
    " compile.c "             \
    " defer.c "               \
    " codegen.c "             \
    " flow_alternative.c "    \
    " flow_branch.c "            \
    " flow.c "               \
    " error.c "               \
    " target.c "              \
    " type.c "

#define CAKE_SOURCE_FILES \
    CAKE_LIB_SOURCE_FILES \
    " main.c "

/*
    Linux: the IDE's backend - Wayland when the session is Wayland and its
    libraries are installed, else X11 (Xft); "wayland" / "x11" choose.
*/
static int wayland = -1;   /* -1: detect */
static const char* user_cflags = "";   /* -cflags "..." */
#define LINUX_IDE_FRONTEND (wayland ? " ide/ide_gui_wayland.c " : " ide/ide_gui_x11.c ")
#define LINUX_IDE_LIBS (wayland ? " -lwayland-client -lwayland-cursor -lxkbcommon -lfontconfig -lfreetype -lpthread -lm " \
                                : " -lX11 -lXft -lXrender -lfontconfig -lfreetype -lpthread -lm ")

#define CAKE_IDE_SOURCE_FILES \
    CAKE_LIB_SOURCE_FILES \
    " tinycthread.c " \
    " ide/ide_gui_core.c " \
    " ide/ide_gui_widgets.c " \
    " ide/ide_gui_editor.c " \
    " ide/ide_shell.c " \
    " ide/ide_themes.c " \
    " ide/ide_highlight.c " \
    " ide/ide_services.c " \
    " ide/ide_cref.c " \
    " ide/ide_compile.c " \
    " ide/ide_project.c " \
    " ide/ide_search.c " \
    " ide/ide_debug.c " \
    " ide/ide_debugger.c " \
    " ide/ide_gui_frame.c "


#define HOEDOWN_SOURCE_FILES \
    " autolink.c "           \
    " buffer.c "             \
    " document.c "           \
    " escape.c "             \
    " hoedown.c "            \
    " html.c "               \
    " html_blocks.c "        \
    " html_smartypants.c "   \
    " stack.c "              \
    " version.c "


 /*
     ---------------------------------------------------------------------------
     Output binary names
     ---------------------------------------------------------------------------
 */

#define CKC_NAME    "cake"
#define CKC89_NAME  "cake89"
#define CAKE_NAME   "cakeide"


  /*
      ---------------------------------------------------------------------------
      Compiler flags (per platform/config)
      ---------------------------------------------------------------------------
  */

#if defined COMPILER_MSVC

#define MSVC_DEBUG_CONFIG_FLAGS \
        " /D_CRTDBG_MAP_ALLOC " \
        " /Od /MDd /RTC1 /Zi "  \
        " /Dstrdup=_strdup "

#define MSVC_RELEASE_CONFIG_FLAGS \
        " /GL /Gy /O2 /MT /Ot " \
        " /DNDEBUG "             \
        " /Dstrdup=_strdup "

#define MSVC_COMMON_FLAGS        \
      " /D_CRT_NONSTDC_NO_WARNINGS " \
      " /wd4996 "                    \
      " /wd4100 "                    \
      " /wd4068 "                    \
      " /wd4090 "                    \
      " /permissive- "               \
      " /GS "                        \
      " /Zc:preprocessor- "          \
      " /utf-8 "                     \
      " /W4 "                        \
      " /Gm- "                       \
      " /std:clatest "               \
      " /Zc:inline "                 \
      " /Gd "                        \
      " /Oy- "                       \
      " /FC "                        \
      " /EHsc "                      \
      " /D_CRT_SECURE_NO_WARNINGS "

#define MSVC_DEBUG_LINK_FLAGS    \
      " /link "                    \
      " /NODEFAULTLIB "            \
      " ucrtd.lib vcruntimed.lib msvcrtd.lib " \
      " Kernel32.lib User32.lib Advapi32.lib " \
      " uuid.lib Ws2_32.lib Rpcrt4.lib Bcrypt.lib "

#define MSVC_RELEASE_LINK_FLAGS  \
      " /link "                    \
      " /NODEFAULTLIB "            \
      " ucrt.lib vcruntime.lib msvcrt.lib " \
      " Kernel32.lib User32.lib Advapi32.lib " \
      " uuid.lib Ws2_32.lib Rpcrt4.lib Bcrypt.lib "

#endif /* COMPILER_MSVC */

#if defined PLATFORM_WINDOWS && defined COMPILER_CLANG

#define CLANG_WIN_DEBUG_FLAGS    " -D_DEBUG -g "
#define CLANG_WIN_RELEASE_FLAGS  " -DNDEBUG "

#define CLANG_WIN_FLAGS          \
      " -Dstrdup=_strdup "         \
      " -Wno-switch "              \
      " -DWIN32 "                  \
      " -D_CRT_SECURE_NO_WARNINGS " \
      " -std=c17 -Wno-multichar "  \
      " -D_MT "                    \
      " -Xlinker /NODEFAULTLIB "   \
      " -lucrt.lib -lvcruntime.lib -lmsvcrt.lib " \
      " -lKernel32.lib -lUser32.lib -lAdvapi32.lib " \
      " -luuid.lib -lWs2_32.lib -lRpcrt4.lib -lBcrypt.lib "

#endif /* PLATFORM_WINDOWS && COMPILER_CLANG */

#if (defined PLATFORM_LINUX || defined PLATFORM_MACOS) && defined COMPILER_CLANG

#define CLANG_UNIX_FLAGS   \
      " -Wall "              \
      " -D_DEFAULT_SOURCE "  \
      " -Wno-unknown-pragmas " \
      " -Wno-multichar "     \
      " -Wno-incompatible-pointer-types-discards-qualifiers " \
      " -std=c17 "

#endif /* (PLATFORM_LINUX || PLATFORM_MACOS) && COMPILER_CLANG */

#if defined COMPILER_GCC && !defined COMPILER_TINYC

#if defined(__CATALINA__)
#define GCC_FLAGS            \
      " -std=gnu11 "           \
      " -D__CATALINA__ "       \
      " -Wall "                \
      " -Wno-multichar "       \
      " -Wno-missing-braces "  \
      " -Wno-unknown-pragmas " \
      " -g "
#else
#define GCC_FLAGS            \
      " -std=gnu11 "           \
      " -Wall "                \
      " -Wno-multichar "       \
      " -Wno-missing-braces "  \
      " -Wno-unknown-pragmas "
#endif /* __CATALINA__ */

#endif /* COMPILER_GCC && !COMPILER_TINYC */

#if defined COMPILER_TINYC

#define TCC_FLAGS " -std=c11 -D_CRT_SECURE_NO_WARNINGS "
#define TCC_DEBUG_FLAGS " -g "
#define TCC_RELEASE_FLAGS " -DNDEBUG "

#if defined PLATFORM_WINDOWS
/* tcc ships no advapi32/shell32 and an old kernel32: tcc_lib gets them from the system dlls (see build_cake_ide) */
#define TCC_IDE_FRONTEND " ide/ide_gui_win32.c -Ltcc_lib -lkernel32 -luser32 -lgdi32 -lshell32 -ladvapi32 -lmsimg32 "
#else
#define TCC_IDE_FRONTEND " -I/usr/include/freetype2 ide/ide_gui_x11.c -lX11 -lXft -lXrender -lfontconfig -lfreetype -lpthread -lm "
#endif

#endif /* COMPILER_TINYC */


static void print_header(const char* text)
{
    const int header_width = 80;
    char upper[256];
    size_t length = 0;
    int left_padding = 0;
    int i = 0;

    for (; text[length] != '\0' && length < sizeof(upper) - 1; length++)
    {
        upper[length] = (char)toupper((unsigned char)text[length]);
    }
    upper[length] = '\0';

    if ((int)length < header_width)
    {
        left_padding = (header_width - (int)length) / 2;
    }

    printf("\n");
    for (i = 0; i < header_width; i++)
    {
        printf("=");
    }
    printf("\n");
    printf("%*s%s\n", left_padding, "", upper);
    for (i = 0; i < header_width; i++)
    {
        printf("=");
    }
    printf("\n\n");

}

static void generate_doc(const char* mdfilename, const char* outfile)
{
    static const char header[] =
        "<!DOCTYPE html>\n"
        "<html>\n"
        "<head>\n"
        "  <meta charset=\"utf-8\">\n"
        "  <link rel=\"stylesheet\" href=\"default.min.css\">\n"
        "  <script src=\"highlight.min.js\"></script>\n"
        "  <script>hljs.highlightAll();</script>\n"
        "  <link rel=\"stylesheet\" href=\"style.css\" />\n"
        "  <script src=\"theme.js\"></script>\n"
        "  <title>Cake C Compiler</title>\n"
        "  <meta name=\"description\" content=\"Cake C Compiler\">\n"
        "  <link rel=\"icon\" type=\"image/x-icon\" href=\"favicon.ico\">\n"
        "\n"        
        "  <script>\n"
        "    // Playground launcher\n"
        "    function launchPlayground(sourceCode) {\n"
        "      var link = \"./playground.html?code=\" + encodeURIComponent(btoa(sourceCode))\n"
        "               + \"&to=\" + encodeURI(\"-2\")\n"
        "               + \"&options=\";\n"
        "      window.open(link, '_blank');\n"
        "    }\n"
        "\n"
        "    // Copy to clipboard\n"
        "    async function copyToClipboard(text, btnElement) {\n"
        "      try {\n"
        "        await navigator.clipboard.writeText(text);\n"
        "        const originalText = btnElement.innerText;\n"
        "        btnElement.innerText = \"Copied!\";\n"
        "        setTimeout(() => {\n"
        "          btnElement.innerText = originalText;\n"
        "        }, 1500);\n"
        "      } catch (err) {\n"
        "        btnElement.innerText = \"Error\";\n"
        "        setTimeout(() => {\n"
        "          btnElement.innerText = \"Copy\";\n"
        "        }, 1000);\n"
        "      }\n"
        "    }\n"
        "\n"
        "    // Check if a code block is marked as runnable\n"
        "    // Supports:\n"
        "    // - HTML comment <!-- runnable --> immediately before <pre>\n"
        "    // - data-runnable=\"true\" attribute on <pre>\n"
        "    // - class=\"runnable\" on <pre> (legacy)\n"
        "    function isRunnable(preElement) {\n"
        "      // Check attribute or class\n"
        "      if (preElement.hasAttribute('data-runnable') && preElement.getAttribute('data-runnable') === 'true') return true;\n"
        "      if (preElement.classList && preElement.classList.contains('runnable')) return true;\n"
        "      \n"
        "      // Check previous sibling for comment\n"
        "      let prev = preElement.previousSibling;\n"
        "      while (prev && prev.nodeType === Node.TEXT_NODE && prev.textContent.trim() === '') {\n"
        "        prev = prev.previousSibling;\n"
        "      }\n"
        "      if (prev && prev.nodeType === Node.COMMENT_NODE) {\n"
        "        const commentText = prev.textContent.trim().toLowerCase();\n"
        "        if (commentText === 'runnable' || commentText === ' runnable ') {\n"
        "          // Optionally remove the comment so it doesn't clutter the DOM\n"
        "          prev.remove();\n"
        "          return true;\n"
        "        }\n"
        "      }\n"
        "      return false;\n"
        "    }\n"
        "\n"
        "    // Wrap each code block in a frame, add Copy (always) and Run (if runnable)\n"
        "    function enhanceCodeSnippets() {\n"
        "      const codeBlocks = Array.from(document.querySelectorAll('pre code.language-c'));\n"
        "      \n"
        "      for (const codeElement of codeBlocks) {\n"
        "        const preElement = codeElement.parentElement;\n"
        "        if (!preElement) continue;\n"
        "        if (preElement.closest('.code-frame')) continue;\n"
        "        \n"
        "        const codeText = codeElement.innerText;\n"
        "        const runnable = isRunnable(preElement);\n"
        "        \n"
        "        // Find original \"try\" button to remove\n"
        "        let tryButton = null;\n"
        "        let tryButtonContainer = null;\n"
        "        let sibling = preElement.nextElementSibling;\n"
        "        while (sibling && !tryButton) {\n"
        "          if (sibling.tagName === 'BUTTON' && sibling.getAttribute('onclick')?.includes('Try(this)')) {\n"
        "            tryButton = sibling;\n"
        "            tryButtonContainer = sibling.parentElement;\n"
        "            break;\n"
        "          }\n"
        "          const btn = sibling.querySelector('button[onclick*=\"Try(this)\"]');\n"
        "          if (btn) {\n"
        "            tryButton = btn;\n"
        "            tryButtonContainer = sibling;\n"
        "            break;\n"
        "          }\n"
        "          sibling = sibling.nextElementSibling;\n"
        "        }\n"
        "        \n"
        "        // Save position before DOM changes\n"
        "        const parent = preElement.parentNode;\n"
        "        const nextSibling = preElement.nextSibling;\n"
        "        \n"
        "        // Create frame\n"
        "        const frameDiv = document.createElement('div');\n"
        "        frameDiv.className = 'code-frame';\n"
        "        \n"
        "        // Move pre element into frame\n"
        "        preElement.remove();\n"
        "        frameDiv.appendChild(preElement);\n"
        "        \n"
        "        // Create action buttons\n"
        "        const actionsDiv = document.createElement('div');\n"
        "        actionsDiv.className = 'code-actions';\n"
        "        \n"
        "        // Copy button (always)\n"
        "        const copyBtn = document.createElement('button');\n"
        "        copyBtn.innerText = 'Copy';\n"
        "        copyBtn.title = 'Copy code to clipboard';\n"
        "        copyBtn.addEventListener('click', (e) => {\n"
        "          e.stopPropagation();\n"
        "          copyToClipboard(codeText, copyBtn);\n"
        "        });\n"
        "        actionsDiv.appendChild(copyBtn);\n"
        "        \n"
        "        // Run button (only if marked runnable)\n"
        "        if (runnable) {\n"
        "          const runBtn = document.createElement('button');\n"
        "          runBtn.innerText = 'Run';\n"
        "          runBtn.title = 'Run in Playground';\n"
        "          runBtn.addEventListener('click', (e) => {\n"
        "            e.stopPropagation();\n"
        "            launchPlayground(codeText);\n"
        "          });\n"
        "          actionsDiv.appendChild(runBtn);\n"
        "        }\n"
        "        \n"
        "        frameDiv.appendChild(actionsDiv);\n"
        "        \n"
        "        // Insert frame\n"
        "        if (parent) {\n"
        "          parent.insertBefore(frameDiv, nextSibling);\n"
        "        } else {\n"
        "          const article = document.querySelector('article');\n"
        "          if (article) article.appendChild(frameDiv);\n"
        "        }\n"
        "        \n"
        "        // Remove original try button and empty container\n"
        "        if (tryButton) {\n"
        "          tryButton.remove();\n"
        "          if (tryButtonContainer && tryButtonContainer.children.length === 0 && !tryButtonContainer.innerText.trim()) {\n"
        "            tryButtonContainer.remove();\n"
        "          }\n"
        "        }\n"
        "      }\n"
        "    }\n"
        "    \n"
        "    // Inline pipeline.svg so it follows the page theme (any theme.js)\n"
        "    function pageIsDark() {\n"
        "      const c = getComputedStyle(document.body).backgroundColor.match(/[\\d.]+/g);\n"
        "      if (!c || (c.length > 3 && parseFloat(c[3]) === 0))\n"
        "        return matchMedia('(prefers-color-scheme: dark)').matches;\n"
        "      return (0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2]) < 128;\n"
        "    }\n"
        "    \n"
        "    function applySvgTheme() {\n"
        "      const dark = pageIsDark();\n"
        "      document.querySelectorAll('svg.pl').forEach(s => {\n"
        "        s.classList.toggle('pl-dark', dark);\n"
        "        s.classList.toggle('pl-light', !dark);\n"
        "      });\n"
        "    }\n"
        "    \n"
        "    async function inlineThemedSvgs() {\n"
        "      for (const img of document.querySelectorAll('img[src$=\"pipeline.svg\"]')) {\n"
        "        try {\n"
        "          const r = await fetch(img.src);\n"
        "          if (!r.ok) continue;\n"
        "          const box = document.createElement('div');\n"
        "          box.innerHTML = await r.text();\n"
        "          const svg = box.querySelector('svg');\n"
        "          if (!svg) continue;\n"
        "          svg.removeAttribute('height');\n"
        "          svg.setAttribute('role', 'img');\n"
        "          svg.setAttribute('aria-label', img.alt);\n"
        "          img.replaceWith(svg);\n"
        "        } catch (e) { /* file:// or offline: keep the <img> */ }\n"
        "      }\n"
        "      applySvgTheme();\n"
        "    }\n"
        "    \n"
        "    document.addEventListener('DOMContentLoaded', () => {\n"
        "      inlineThemedSvgs();\n"
        "      const mo = new MutationObserver(applySvgTheme);\n"
        "      mo.observe(document.documentElement, { attributes: true });\n"
        "      mo.observe(document.body, { attributes: true });\n"
        "      mo.observe(document.head, { attributes: true, subtree: true });\n"
        "      matchMedia('(prefers-color-scheme: dark)').addEventListener('change', applySvgTheme);\n"
        "    });\n"
        "    \n"
        "    document.addEventListener('DOMContentLoaded', () => {\n"
        "      enhanceCodeSnippets();\n"
        "      if (typeof hljs !== 'undefined' && hljs.highlightAll) {\n"
        "        hljs.highlightAll();\n"
        "      }\n"
        "    });\n"
        "    \n"        
        "  </script>\n"
        "\n"
        "</head>\n"
        "<body>\n"
        "  <article style=\"max-width: 40em; margin:auto\">\n"
        "    <p><a href=\"index.html\">Home</a>"
        " | <a href=\"manual.html\">Manual</a>"
        " | <a href=\"flow.html\">Static Analysis</a>"
        " | <a href=\"playground.html\">Playground</a></p>\n"
        "    <article>\n"
        "    <h1>Cake - C23 and Beyond</h1>\n";

    static const char footer[] = "</article></body></html>";

    char cmd[200];

    FILE* f = fopen(outfile, "w");
    if (!f) { printf("error: could not open %s for writing\n", outfile); exit(1); }
    fwrite(header, 1, strlen(header), f);
    fclose(f);

    snprintf(cmd, sizeof cmd,
             RUN EXE("hoedown") " --html-toc --toc-level 3 --tables --autolink --fenced-code %s >> %s",
             mdfilename, outfile);
    execute_cmd(cmd);

    snprintf(cmd, sizeof cmd,
             RUN EXE("hoedown") " --toc-level 3 --tables --autolink --fenced-code %s >> %s",
             mdfilename, outfile);
    execute_cmd(cmd);

    f = fopen(outfile, "a");
    if (!f) { printf("error: could not open %s for appending\n", outfile); exit(1); }
    fwrite(footer, 1, strlen(footer), f);
    fclose(f);
}

static void build_tools(void)
{
    print_header("Build tools");

    echo_chdir("./tools");
    execute_cmd(CC CC_C99 " -D_CRT_SECURE_NO_WARNINGS maketest.c "           CC_OUTPUT("../" EXE("maketest")));
    execute_cmd(CC CC_C99 " -D_CRT_SECURE_NO_WARNINGS amalgamator.c "        CC_OUTPUT("../" EXE("amalgamator")));
    execute_cmd(CC CC_C99 " -D_CRT_SECURE_NO_WARNINGS -I.. " CC_NO_UNKNOWN_PRAGMA_WARNING " embed.c ../fs.c ../error.c "
                CC_OUTPUT("../" EXE("embed")));    
    execute_cmd(CC CC_C99 " -D_CRT_SECURE_NO_WARNINGS loc.c "                CC_OUTPUT("../" EXE("loc")));

    echo_chdir("./hoedown");
    execute_cmd(CC CC_C99 HOEDOWN_SOURCE_FILES CC_OUTPUT("../../" EXE("hoedown")));

    echo_chdir("../..");
}

static void build_docs(void)
{
    print_header("Build docs");

    generate_doc("../manual.md", "./web/manual.html");
    generate_doc("../README.md", "./web/index.html");
    generate_doc("../diagnostics.md", "./web/diagnostics.html");
    generate_doc("../flow.md", "./web/flow.html");

    remove(EXE("hoedown"));
}

static void build_inner_tests(void)
{
    print_header("Build inner tests");
    execute_cmd(RUN EXE("maketest") " unit_test.c " CAKE_SOURCE_FILES);
}

static void build_embedded_files(void)
{
    print_header("Build embedded files");
    execute_cmd(RUN EXE("embed") " ./include" );
    execute_cmd(RUN EXE("embed") " ./include/builtins" );
    execute_cmd(RUN EXE("embed") " ./include/sys" );
}

static void build_amalgamation(void)
{
    print_header("Build amalgamated file (lib.c)");
    execute_cmd(RUN EXE("amalgamator") " -olib.c " CAKE_LIB_SOURCE_FILES);
}

static void build_web_samples(void)
{
    /* Keep web samples in sync with the samples folder */
    print_header("Build web samples (samples.js)");

    echo_chdir("./tools");
    execute_cmd(CC CC_C99 " -D_CRT_SECURE_NO_WARNINGS makesamples.c " CC_OUTPUT("../" EXE("makesamples")));
    echo_chdir("..");
    execute_cmd(RUN EXE("makesamples") " ./samples");
#ifdef _WIN32
    execute_cmd("copy samples.js web\\samples.js");
#else
    execute_cmd("cp samples.js web/samples.js");
#endif
    remove(EXE("makesamples"));
    remove("samples.js");
}

static void build_cake(int debug, const char* test_flag)
{
    print_header("Build cake");

#if defined COMPILER_MSVC

    const char* msvc_config = debug ? MSVC_DEBUG_CONFIG_FLAGS : MSVC_RELEASE_CONFIG_FLAGS;
    const char* msvc_link = debug ? MSVC_DEBUG_LINK_FLAGS : MSVC_RELEASE_LINK_FLAGS;

    char* cmd = calloc(4000, sizeof(char));

    snprintf(cmd, 4000, "cl %s%s%s %s /Fe:" EXE(CKC_NAME) CAKE_SOURCE_FILES "%s ",
             msvc_config,
             MSVC_COMMON_FLAGS,
             test_flag,
             user_cflags,
             msvc_link);

    execute_cmd(cmd);

    free(cmd);

#endif /* COMPILER_MSVC */

#if defined PLATFORM_WINDOWS && defined COMPILER_CLANG

    const char* clang_win_config = debug ? CLANG_WIN_DEBUG_FLAGS : CLANG_WIN_RELEASE_FLAGS;

    char cmd[4000];
    snprintf(cmd, sizeof cmd, "clang %s%s%s %s -o " EXE(CKC_NAME) " %s",
             clang_win_config, CLANG_WIN_FLAGS, test_flag, user_cflags, CAKE_SOURCE_FILES);
    execute_cmd(cmd);

#endif /* PLATFORM_WINDOWS && COMPILER_CLANG */

#if (defined PLATFORM_LINUX || defined PLATFORM_MACOS) && defined COMPILER_CLANG

    const char* clang_unix_config = debug ? " -g " : " -DNDEBUG -O3 ";

    char cmd[4000];
    snprintf(cmd, sizeof cmd, "clang %s%s%s %s -o " CKC_NAME " %s",
             CLANG_UNIX_FLAGS, clang_unix_config, test_flag, user_cflags, CAKE_SOURCE_FILES);
    execute_cmd(cmd);

#endif /* (PLATFORM_LINUX || PLATFORM_MACOS) && COMPILER_CLANG */

#if defined COMPILER_GCC && !defined COMPILER_TINYC
    {
    const char* gcc_config = debug ? " -g " : " -DNDEBUG -O3 ";

    char cmd[4000];
    snprintf(cmd, sizeof cmd, "gcc %s %s %s %s -o " CKC_NAME " %s",
             GCC_FLAGS, gcc_config, test_flag, user_cflags, CAKE_SOURCE_FILES);
    execute_cmd(cmd);
    }
#endif /* COMPILER_GCC && !COMPILER_TINYC */

#if defined COMPILER_TINYC

    char cmd[4000];
    snprintf(cmd, sizeof cmd, "tcc %s%s%s %s -o " EXE(CKC_NAME) " %s",
             TCC_FLAGS, debug ? TCC_DEBUG_FLAGS : TCC_RELEASE_FLAGS, test_flag, user_cflags, CAKE_SOURCE_FILES);
    execute_cmd(cmd);

#endif /* COMPILER_TINYC */
}

/*
 * The IDE never links unit_test.c, so it must never be compiled with -DTEST -
 * doing so pulls in TEST-guarded test functions (via the assert() macro in
 * unit_test.h) that reference g_unit_test_error_count/g_unit_test_success_count,
 * which are only defined when main.c's include of unit_test.c is compiled in.
 * Linking those into the IDE fails with unresolved externals.
 * That is why this function takes no test_flag.
 */
static void build_cake_ide(int debug)
{
    print_header("Build cake IDE");

#if defined COMPILER_MSVC

    const char* msvc_config = debug ? MSVC_DEBUG_CONFIG_FLAGS : MSVC_RELEASE_CONFIG_FLAGS;

    execute_cmd("rc /nologo ide/ide.rc");

    char* cmd = calloc(4000, sizeof(char));
    snprintf(cmd, 4000, "cl %s%s %s /Fe:" EXE(CAKE_NAME) " ide/ide_gui_win32.c ide/ide.res  %s",
             MSVC_COMMON_FLAGS, msvc_config, user_cflags, CAKE_IDE_SOURCE_FILES);
    execute_cmd(cmd);
    free(cmd);

#endif /* COMPILER_MSVC */

#if defined PLATFORM_WINDOWS && defined COMPILER_CLANG

    const char* clang_win_config = debug ? CLANG_WIN_DEBUG_FLAGS : CLANG_WIN_RELEASE_FLAGS;

    char cmd[4000];
    /* /NODEFAULTLIB in CLANG_WIN_FLAGS drops the backend's #pragma comment(lib) */
    snprintf(cmd, sizeof cmd, "clang %s%s %s ide/ide_gui_win32.c -lGdi32.lib -lShell32.lib -lMsimg32.lib -o " EXE(CAKE_NAME) " %s",
             clang_win_config, CLANG_WIN_FLAGS, user_cflags, CAKE_IDE_SOURCE_FILES);
    execute_cmd(cmd);

#endif /* PLATFORM_WINDOWS && COMPILER_CLANG */

#if (defined PLATFORM_LINUX || defined PLATFORM_MACOS) && defined COMPILER_CLANG

    const char* clang_unix_config = debug ? " -g " : " -DNDEBUG -O3 ";

    char cmd[4000];
    /* Use Cocoa frontend on macOS, X11 frontend on Linux. */
#if defined PLATFORM_MACOS
    snprintf(cmd, sizeof cmd, "clang %s%s %s ide/ide_gui_cocoa.c  -framework Cocoa -framework CoreText -framework CoreGraphics -lobjc -o " EXE(CAKE_NAME) " %s",
         CLANG_UNIX_FLAGS, clang_unix_config, user_cflags, CAKE_IDE_SOURCE_FILES);
    execute_cmd(cmd);
#else
    /*
        Xft.h pulls in <ft2build.h>, which on Debian/Ubuntu lives under
        /usr/include/freetype2 rather than directly on the default
        include path, so it must be added explicitly.
    */
    snprintf(cmd, sizeof cmd, "clang %s%s %s -I/usr/include/freetype2  %s %s -o " EXE(CAKE_NAME) " %s",
         CLANG_UNIX_FLAGS, clang_unix_config, user_cflags, LINUX_IDE_FRONTEND, LINUX_IDE_LIBS, CAKE_IDE_SOURCE_FILES);
    execute_cmd(cmd);
#endif

#endif /* (PLATFORM_LINUX || PLATFORM_MACOS) && COMPILER_CLANG */

#if defined COMPILER_GCC && !defined COMPILER_TINYC
    {
    const char* gcc_config = debug ? " -g " : " -DNDEBUG -O3 ";

    char cmd[4000];
    /* Use Cocoa frontend on macOS, X11 frontend on Linux. */
#if defined PLATFORM_MACOS
    snprintf(cmd, sizeof cmd, "gcc %s %s %s ide/ide_gui_cocoa.c  -framework Cocoa -framework CoreText -framework CoreGraphics -lobjc -o " EXE(CAKE_NAME) " %s",
         GCC_FLAGS, gcc_config, user_cflags, CAKE_IDE_SOURCE_FILES);
    execute_cmd(cmd);
#else
    /*
        Xft.h pulls in <ft2build.h>, which on Debian/Ubuntu lives under
        /usr/include/freetype2 rather than directly on the default
        include path, so it must be added explicitly.
    */
    snprintf(cmd, sizeof cmd, "gcc %s %s %s -I/usr/include/freetype2  %s %s -o " EXE(CAKE_NAME) " %s",
         GCC_FLAGS, gcc_config, user_cflags, LINUX_IDE_FRONTEND, LINUX_IDE_LIBS, CAKE_IDE_SOURCE_FILES);
    execute_cmd(cmd);
#endif
    }
#endif /* COMPILER_GCC && !COMPILER_TINYC */

#if defined COMPILER_TINYC

#if defined PLATFORM_WINDOWS
    mkdir("tcc_lib", 0777);
    execute_cmd("tcc -impdef %SystemRoot%/System32/kernel32.dll -o tcc_lib/kernel32.def");
    execute_cmd("tcc -impdef %SystemRoot%/System32/advapi32.dll -o tcc_lib/advapi32.def");
    execute_cmd("tcc -impdef %SystemRoot%/System32/shell32.dll -o tcc_lib/shell32.def");
    execute_cmd("tcc -impdef %SystemRoot%/System32/msimg32.dll -o tcc_lib/msimg32.def");
#endif

#if defined PLATFORM_MACOS
    /* tcc cannot link the Cocoa frameworks and macOS has no X11 */
    printf("skipping cake IDE: not supported with tcc on macOS\n");
#else
    char cmd[4000];
    snprintf(cmd, sizeof cmd, "tcc %s%s %s " TCC_IDE_FRONTEND "-o " EXE(CAKE_NAME) " %s",
             TCC_FLAGS, debug ? TCC_DEBUG_FLAGS : TCC_RELEASE_FLAGS, user_cflags, CAKE_IDE_SOURCE_FILES);
    execute_cmd(cmd);
#endif

#endif /* COMPILER_TINYC */
}

static void generate_config(void)
{
    print_header("Generate config (cake.json)");
    execute_cmd(RUN EXE(CKC_NAME) " -autoconfig");
}

/*
 * Windows: cake-<version>-setup.exe (files listed in tools/win_installer.h)
 * Linux / macOS: cake-<version>-<os>.tar.gz with tools/unix_install.sh
 */
static void build_installer(void)
{
#if defined COMPILER_MSVC

    /* the setup has the architecture of the compiler that builds it (an x86 one installs into Program Files (x86)) */
#if defined(_M_ARM64)
#define INSTALLER_ARCH "arm64"
#elif defined(_WIN64)
#define INSTALLER_ARCH "x64"
#else
#define INSTALLER_ARCH "x86"
#endif

    print_header("Build installer (cake-" CAKE_VERSION "-" INSTALLER_ARCH "-setup.exe)");

    echo_chdir("./tools");
    /* not named *install*: Windows asks elevation for 32-bit exes with that name */
    execute_cmd(CC " -nologo win_installer.c -Fe:win_pack.exe");
    execute_cmd(RUN "win_pack.exe ..\\cake-" CAKE_VERSION "-" INSTALLER_ARCH "-setup.exe");
    remove("win_installer.obj");
    remove("win_pack.exe");
    echo_chdir("..");
#endif

#if defined PLATFORM_LINUX || defined PLATFORM_MACOS
    /*
     * cake-<version>-<os>.tar.gz with the files and install.sh (tools/unix_install.sh):
     *   tar xzf cake-<version>-<os>.tar.gz
     *   cd cake-<version>-<os> && sudo ./install.sh
     */
#if defined PLATFORM_MACOS
#define PACKAGE_NAME "cake-" CAKE_VERSION "-macos"
#elif defined ARCH_ARM64
#define PACKAGE_NAME "cake-" CAKE_VERSION "-linux-arm64"
#elif defined ARCH_ARM32
#define PACKAGE_NAME "cake-" CAKE_VERSION "-linux-arm32"
#else
#define PACKAGE_NAME "cake-" CAKE_VERSION "-linux-x64"
#endif
    print_header("Build installer (" PACKAGE_NAME ".tar.gz)");

    execute_cmd("rm -rf " PACKAGE_NAME " && mkdir -p " PACKAGE_NAME "/include");
    execute_cmd("cp -r " CKC_NAME " " CAKE_NAME " cake.json samples web " PACKAGE_NAME "/");
    execute_cmd("cp include/*.h " PACKAGE_NAME "/include/");
    execute_cmd("mkdir -p " PACKAGE_NAME "/tools && cp loc amalgamator maketest " PACKAGE_NAME "/tools/");
    execute_cmd("cp tools/unix_install.sh " PACKAGE_NAME "/install.sh && chmod +x " PACKAGE_NAME "/install.sh");
    execute_cmd("echo " CAKE_VERSION " > " PACKAGE_NAME "/VERSION");
    execute_cmd("tar czf " PACKAGE_NAME ".tar.gz " PACKAGE_NAME);
    execute_cmd("rm -rf " PACKAGE_NAME);
#endif
}

static void run_cake_on_own_source(const char* cake_flags)
{
    char* self;
    print_header("Run cake on its own source");

    /*
       Warnings that are off by default but that cake's own source is kept
       clean of, so dogfooding catches a regression the moment it lands:

         06  unreferenced formal parameter -- remove it, or (when it is
             used only under some #ifdef) mark it used in the other branch;
             a //lint cannot work here because it is per-configuration.
         82  parameter could point to const
         83  parameter set but not used
         84  variable set but not used

       Named explicitly rather than relying on the defaults, so this stays
       enforced whichever way fill_options is configured.
    */
    self = calloc(2000, sizeof(char));

#if defined COMPILER_MSVC
    snprintf(self, 2000, RUN EXE(CKC_NAME) " -DTEST -flow  -const-literal %s " CAKE_SOURCE_FILES, cake_flags);
#elif defined PLATFORM_WINDOWS && defined COMPILER_CLANG
    snprintf(self, 2000, RUN EXE(CKC_NAME) " -DTEST -flow  -w06 -w082 -w083 -w084 %s " CAKE_SOURCE_FILES, cake_flags);
#elif (defined PLATFORM_LINUX || defined PLATFORM_MACOS) && defined COMPILER_CLANG
    snprintf(self, 2000, "./" EXE(CKC_NAME) " -DTEST -flow  -w06 -w082 -w083 -w084 %s " CAKE_SOURCE_FILES, cake_flags);
#elif defined COMPILER_GCC && !defined COMPILER_TINYC
    snprintf(self, 2000, "./" CKC_NAME " -DTEST -flow  -w06 -w082 -w083 -w084 " CAKE_SOURCE_FILES);
#elif defined COMPILER_TINYC
    snprintf(self, 2000, RUN EXE(CKC_NAME) " -DTEST -flow  -w06 -w082 -w083 -w084 %s " CAKE_SOURCE_FILES, cake_flags);
#elif defined COMPILER_CATALINA
    snprintf(self, 2000, RUN EXE(CKC_NAME) " -DTEST -flow  -w06 -w082 -w083 -w084 %s " CAKE_SOURCE_FILES, cake_flags);
#endif

    execute_cmd(self);
    free(self);
}

static void build_cake89(const char* test_flag)
{
    print_header("Build cake89");

#if defined COMPILER_MSVC

#ifdef _WIN64
    echo_chdir("./x86_64-pc-windows-msvc/");
#else
    echo_chdir("./i686-pc-windows-msvc/");
#endif

    char* cmd = calloc(2000, sizeof(char));
    snprintf(cmd, 2000, "cl %s /Fe:" EXE(CKC89_NAME) " " CAKE_SOURCE_FILES, test_flag);
    execute_cmd(cmd);
    free(cmd);

    copy_file(EXE(CKC89_NAME), "../../src/" EXE(CKC89_NAME));
    echo_chdir("../../src");

#endif /* COMPILER_MSVC */

#if (defined PLATFORM_LINUX || defined PLATFORM_MACOS) && defined COMPILER_CLANG

    char* cmd89 = calloc(2000, sizeof(char));
    snprintf(cmd89, 2000, "clang -Wno-multichar %s -o " CKC89_NAME " " CAKE_SOURCE_FILES, test_flag);
    execute_cmd(cmd89);
    free(cmd89);

#endif /* (PLATFORM_LINUX || PLATFORM_MACOS) && COMPILER_CLANG */

#if defined COMPILER_GCC && !defined COMPILER_TINYC

#if defined ARCH_ARM64
    echo_chdir("./aarch64-linux-gnu-gcc/");
#elif defined ARCH_ARM32
    echo_chdir("./arm-linux-gnueabihf-gcc/");
#else
    echo_chdir("./x86_64-linux-gnu-gcc/");
#endif
    {
    char* cmd = calloc(2000, sizeof(char));
    snprintf(cmd, 2000, "gcc %s -o " CKC89_NAME " " CAKE_SOURCE_FILES, test_flag);
    execute_cmd(cmd);
    free(cmd);
    }

    execute_cmd("cp " CKC89_NAME " ../" CKC89_NAME);
    echo_chdir("../");

#endif /* COMPILER_GCC && !COMPILER_TINYC */

#if defined COMPILER_TINYC

    /* the generated code is in the folder of cake's default target */
#if defined PLATFORM_WINDOWS
    echo_chdir("./x86_64-w64-mingw32-tcc/");
#elif defined PLATFORM_MACOS
    echo_chdir("./aarch64-apple-darwin-tcc/");
#else
    echo_chdir("./x86_64-linux-gnu-tcc/");
#endif
    char* cmd = calloc(2000, sizeof(char));
    snprintf(cmd, 2000, "tcc %s -o " EXE(CKC89_NAME) " " CAKE_SOURCE_FILES, test_flag);
    execute_cmd(cmd);
    free(cmd);

#if defined PLATFORM_WINDOWS
    copy_file(EXE(CKC89_NAME), "../" EXE(CKC89_NAME));
#else
    execute_cmd("cp -p " CKC89_NAME " ../" CKC89_NAME); /* keeps the exec bit */
#endif
    echo_chdir("..");

#endif /* COMPILER_TINYC */
}

/*
 * run_generated_tests() - behavior tests of the generated C.
 *
 * Each C file under ../tests/run-tests is transpiled with `cake_exe`, the output is
 * compiled with the host compiler (CC) and executed. A test passes when cake
 * reports nothing and the program exits with 0 (tests end with
 * `return failures;`), so these check what the generated code DOES and need
 * no expected-output file per platform.
 */
static void run_generated_tests(const char* title, const char* cake_exe, const char* cake_flags)
{
    const char* dir = "../tests/run-tests";
    const char* out_dir = "../tests/run-tests/out";
    int count = 0;
#ifdef PLATFORM_WINDOWS
    WIN32_FIND_DATAA data;
    HANDLE h;
#else
    DIR* d;
    struct dirent* entry;
#endif

    print_header(title);

    mkdir(out_dir, 0777);

#ifdef PLATFORM_WINDOWS
    h = FindFirstFileA("..\\tests\\run-tests\\*.c", &data);
    if (h == INVALID_HANDLE_VALUE)
    {
        printf("no tests found in %s\n", dir);
        exit(1);
    }
    do
    {
        const char* name = data.cFileName;
        char base[512] = { 0 };
        char cmd[4096] = { 0 };
        int result;
#else
    d = opendir(dir);
    if (d == NULL)
    {
        printf("cannot open %s\n", dir);
        exit(1);
    }
    while ((entry = readdir(d)) != NULL)
    {
        const char* name = entry->d_name;
        const size_t len = strlen(name);
        char base[512] = { 0 };
        char cmd[4096] = { 0 };
        int result;
        if (len < 3 || strcmp(name + len - 2, ".c") != 0)
        {
            continue;
        }
#endif
#if defined COMPILER_TINYC
        /* tcc does not link __atomic_* here (no libtcc1 support on windows, no libatomic for tcc on linux) */
        if (strncmp(name, "atomic_", 7) == 0)
        {
            continue;
        }
#endif
        snprintf(base, sizeof base, "%s", name);
        base[strlen(base) - 2] = '\0'; /* drop .c */

        /* 1. cake: source -> generated C */
        snprintf(cmd, sizeof cmd,
                 RUN "%s %s -fdiagnostics-color=never -wd20 -wd85 -test-mode -o %s/%s.c %s/%s",
                 cake_exe, cake_flags, out_dir, base, dir, name);
        execute_cmd(cmd);

        /* 2. host compiler: generated C -> executable */
#ifdef COMPILER_MSVC
        snprintf(cmd, sizeof cmd, CC " /nologo /w %s/%s.c /Fe:%s/%s.exe", out_dir, base, out_dir, base);
#elif defined PLATFORM_LINUX && !defined COMPILER_TINYC
        /* generic __atomic_load/__atomic_compare_exchange live in libatomic */
        snprintf(cmd, sizeof cmd, CC " -w %s/%s.c -o %s/%s -latomic", out_dir, base, out_dir, base);
#else
        snprintf(cmd, sizeof cmd, CC " -w %s/%s.c -o %s/%s", out_dir, base, out_dir, base);
#endif
        execute_cmd(cmd);

        /* 3. run it; non-zero exit is the test's failure count */
        snprintf(cmd, sizeof cmd, "%s/%s" EXE(""), out_dir, base);
#ifdef PLATFORM_WINDOWS
        {
            char* p;
            for (p = cmd; *p; p++)
            {
                if (*p == '/')
                {
                    *p = '\\';
                }
            }
        }
#endif
        printf("%s\n", cmd);
        fflush(stdout);
        result = system_like(cmd);
        if (result != 0)
        {
            printf("TEST FAILED: %s/%s exited with %d\n", dir, name, result);
            printf("generated file: %s/%s.c\n", out_dir, base);
            exit(1);
        }
        count++;
#ifdef PLATFORM_WINDOWS
    }
    while (FindNextFileA(h, &data));
    FindClose(h);
#else
    }
    closedir(d);
#endif

    printf("%d generated-code tests passed\n", count);
}

static void run_test_suites(const char* title, const char* cake_exe, const char* cake_flags)
{
    int i;
    char cmd[1024];
    const char* suites[] = {
        " -fdiagnostics-color=never ../tests/en-cpp-reference-c/*.c -wd20 -wd39 -wd44 -wd74 -wd85 -wd88 -test-mode",
        " -fdiagnostics-color=never -wd20 -wd85 ../tests/unit-tests/*.c -test-mode",
        " -fdiagnostics-color=never -wd20 -wd82 -wd85 ../tests/unit-tests/flow3/*.c -test-mode",
    };

    print_header(title);

    snprintf(cmd, sizeof cmd, RUN "%s -selftest", cake_exe);
    execute_cmd(cmd);

    for (i = 0; i < 3; i++)
    {
        snprintf(cmd, sizeof cmd, RUN "%s %s %s", cake_exe, cake_flags, suites[i]);
        execute_cmd(cmd);
    }
}

static void run_tests(const char* cake_flags)
{
    /* the generated-code tests run again with bitfields lowered to integers */
    char no_bitfields_flags[1024] = { 0 };
    snprintf(no_bitfields_flags, sizeof no_bitfields_flags, "%s -no-bitfields", cake_flags);

    run_test_suites("Run tests", EXE(CKC_NAME), cake_flags);
    run_generated_tests("Run generated-code tests", EXE(CKC_NAME), cake_flags);
    run_generated_tests("Run generated-code tests (-no-bitfields)", EXE(CKC_NAME), no_bitfields_flags);

    run_test_suites("Run tests (cake89)", EXE(CKC89_NAME), cake_flags);
    run_generated_tests("Run generated-code tests (cake89)", EXE(CKC89_NAME), cake_flags);
    run_generated_tests("Run generated-code tests (cake89, -no-bitfields)", EXE(CKC89_NAME), no_bitfields_flags);

    printf("Other test cases:\n");
    printf("  " CKC_NAME " ../tests/unit-tests/failing/*.c -test-mode\n");
}

int main(int argc, char* argv[])
{
    int fast = 0;
    int full = 0;
    int run_test_suite = 0;
    int debug = 0;
    int cake_headers = 0;
    int no_ide = 0;
    int test_full = 0;
    int no_build = 0;
    int test_flow = 0;
    int i;
    const char* test_flag;
    const char* cake_flags;

    print_header("Cake Build " CAKE_VERSION);

    for (i = 1; i < argc; i++)
    {
        if (strcmp(argv[i], "fast") == 0)
        {
            fast = 1;
        }
        else if (strcmp(argv[i], "full") == 0)
        {
            full = 1;
        }
        else if (strcmp(argv[i], "test") == 0)
        {
            /* test is full plus actually running the test suite */
            full = 1;
            run_test_suite = 1;
        }
        else if (strcmp(argv[i], "debug") == 0)
        {
            debug = 1;
        }
        else if (strcmp(argv[i], "wayland") == 0)
        {
            wayland = 1;   /* Linux: the IDE talks Wayland itself, not through XWayland */
        }
        else if (strcmp(argv[i], "x11") == 0)
        {
            wayland = 0;
        }
        else if (strcmp(argv[i], "-cake-headers") == 0)
        {
            /*
                every cake run (self-analysis, cake89, test suites) uses the
                bundled headers instead of the system ones
            */
            cake_headers = 1;
        }
        else if (strcmp(argv[i], "-test-full") == 0)
        {
            test_full = 1;
        }
        else if (strcmp(argv[i], "-test-flow") == 0)
        {
            test_flow = 1;
        }
        else if (strcmp(argv[i], "-no-build") == 0)
        {
            no_build = 1;
        }
        else if (strcmp(argv[i], "-no-ide") == 0)
        {
            no_ide = 1;
        }
        else if (strcmp(argv[i], "-cflags") == 0 && i + 1 < argc)
        {
            i++;
            user_cflags = argv[i];
        }
        else
        {
            const int help = strcmp(argv[i], "-help") == 0;
            if (!help)
            {
                printf("unrecognized option: %s\n", argv[i]);
            }
            printf("usage: %s [fast] [full] [test] [debug] [wayland|x11] [-cake-headers] [-test-full] [-test-flow] [-no-build] [-no-ide] [-cflags \"...\"] [-help]\n", argv[0]);
            printf("  fast  - only compile the IDE\n");
            printf("  full  - build everything with -DTEST, but do not run the test suite\n");
            printf("  test  - same as full, and run the test suite afterwards\n");
            printf("  debug - build without optimizations/-DNDEBUG\n");
            printf("  wayland, x11 - Linux: the IDE's backend (default: Wayland in a Wayland session\n"
                   "                with its libraries installed, else X11)\n");
            printf("  -cake-headers - run cake with its bundled headers (cake89 and tests)\n");
            printf("  -test-full - same as test, then runs the tests again with -cake-headers\n");
            printf("  -test-flow - only build cake and run the tests in ../tests/unit-tests/flow3\n");
            printf("  -no-build - do not build docs, tools, cake or the IDE with the native compiler,\n"
                   "              only run cake on its own source, build cake89 and run the tests\n"
                   "              (used by -test-full on its second pass)\n");
            printf("  -no-ide - do not compile the IDE\n");
            printf("  -cflags \"...\" - extra compiler flags for cake and the IDE\n");
            printf("  -help - show this help\n");
            return help ? 0 : 1;
        }
    }

    if (test_full)
    {
        /* run this same build twice: first as is, then with cake's own headers */
        char cmd[2048];
        size_t n = (size_t)snprintf(cmd, sizeof cmd, "\"%s\"", argv[0]);

        for (i = 1; i < argc; i++)
        {
            if (strcmp(argv[i], "-test-full") != 0 && n < sizeof cmd)
            {
                n += (size_t)snprintf(cmd + n, sizeof cmd - n, " \"%s\"", argv[i]);
            }
        }

        if (n < sizeof cmd)
        {
            n += (size_t)snprintf(cmd + n, sizeof cmd - n, " test");
        }

        execute_cmd(cmd); /* exits on failure */

        print_header("Second pass: -cake-headers");

        if (n < sizeof cmd)
        {
            snprintf(cmd + n, sizeof cmd - n, " -cake-headers -no-build");
        }
        execute_cmd(cmd);
        return 0;
    }

#if defined PLATFORM_LINUX
    if (wayland < 0)
    {
        const char* session = getenv("WAYLAND_DISPLAY");
        wayland = session && session[0] &&
                  system("pkg-config --exists wayland-client wayland-cursor xkbcommon freetype2 fontconfig") == 0;
    }
    printf("IDE backend: %s\n", wayland ? "Wayland" : "X11");
#else
    wayland = 0;
#endif

    if (no_build)
    {
        fast = 1;
        no_ide = 1;
    }

    /* full is the opposite of fast */
    if (full && !no_build)
    {
        fast = 0;
    }

    test_flag = full ? " -DTEST " : "";
    cake_flags = cake_headers ? " -cake-headers " : "";

    if (test_flow)
    {
        char cmd[1024];
        build_cake(debug, " -DTEST ");
        print_header("Run flow tests");
        snprintf(cmd, sizeof cmd,
                 RUN EXE(CKC_NAME) " %s -fdiagnostics-color=never -wd20 -wd82 -wd85 ../tests/unit-tests/flow3/*.c -test-mode",
                 cake_flags);
        execute_cmd(cmd);
        print_header("Build succeeded");
        return 0;
    }

    if (!fast)
    {
        build_tools();
        build_docs();
        build_web_samples();
        build_inner_tests();
        build_embedded_files();
        build_amalgamation();
    }

    if (!fast)
    {
        build_cake(debug, test_flag);
    }
    if (!no_ide)
    {
        build_cake_ide(debug);
    }

#ifndef CAKE_HEADERS
    if (!fast)
    {
        generate_config();
        if (!no_ide)
        {
            build_installer(); /* needs cake.json */
        }
    }
#endif

    if (full)
    {
        run_cake_on_own_source(cake_flags);
        build_cake89(test_flag);
    }


    if (run_test_suite)
    {
        run_tests(cake_flags);
    }

    print_header("Build succeeded");

    return 0;
}