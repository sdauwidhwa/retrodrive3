# Styles


## Symbols
snake case for member variable, member methods, local variables  
Global objects have `g_` prefix.  
Member variable of non POD types has prefix `m_`.  
Pointers has extra prefix of "p_".  
Arrays add `v_` to prefix.  
```
int     m_count;
Item*   m_p_items;
char*   p_str;
int**   pp_counter;
pvp_users // a pointer to array of pointers to users.  
ppv_users // a pointer to pointer of array of consecutive user objects.  
```



c++ functions uses auto and return type declared on the right  
```
auto method(int a) -> int;  
```

for methods that returns and variables that represents a bool, add prefix wz (for whether)  
```
auto wz_empty() const -> bool; // return if it is empty  
void wz_empty();               // make it empty  
```

## Implementations in header
For current stage put implementation in headers.  
Except when second hand packaging libraries, included library symbols should stay in cpp files so usage does not get full library include.

## POD struct initialization
Use designated initializer syntax on POD structs, mostly vulkan create info.


## Avoid method used only once
When need to describe a block of code, use comment and braces.


## Aggressive nesting
When a type is mostly used as a member of another type, nest it.


## Vulkan CreateInfo named as desc
Variables of vulkan create info prefer names of `desc` or similar like `desc_texture`.  
A convention borrowed from D3D.

## goto is allowed
And preferred over adding a method used only once. Equally preferred versus lambda.  
However, 2 goto statements are not allowed to intersect. One wrapping another is still allowed.  
